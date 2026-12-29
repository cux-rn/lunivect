/*
 * svgc - turns .svg files into data that a program carries: C source, or one .lnvd file (RFC-0056 §4). Needs only Lunivect::Core.
 * SPDX-License-Identifier: MIT
 */
#include "svg_internal.h"

#include "lunivect/core/files.h"
#include "lunivect/core/fs.h"
#include "lunivect/core/text.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <shellapi.h>
#endif

#define SC_MAX_FILE ((size_t)16u * 1024u * 1024u)
#define SC_MAX_NAME 200u

enum { SC_FINE = 0, SC_LEFT_OUT = 1, SC_USAGE = 2 };     /* what the program returns; SC_LEFT_OUT: also a file that is broken */

static const struct {
    const char *name, *text;
} k_kinds[12] = {
    {"text", "text is not drawn; turn it into outlines in the drawing program (Inkscape: Path > Object to Path)"},
    {"filter", "a filter is left out; a shadow or a blur can come from the widget or the canvas instead"},
    {"image", "a picture in the picture is left out"},
    {"external", "a reference to something outside of the file is not followed"},
    {"animation", "an animation is left out: it is drawn as if it were not there"},
    {"script", "a script is left out"},
    {"pattern", "a pattern is left out: its fallback color is drawn, or nothing"},
    {"marker", "arrow heads and other markers are left out; turn the line into a path"},
    {"style", "a rule or a value of a style is not read"},
    {"gradient", "a gradient with a focal point or more than 16 stops: something near is drawn"},
    {"blend", "mix-blend-mode, vector-effect, or too many groups in each other: drawn without"},
    {"broken", "a path, a number or a reference is broken"},
};

typedef struct ScFile {
    char *path;                        /* as it was given */
    char *name;                        /* without folders and ".svg" */
    char *symbol;                      /* the prefix and the name, as C has it */
    uint8_t *data;                     /* LNVD */
    size_t size;
} ScFile;

typedef struct ScRun {
    LnvContext *ctx;
    const LnvAllocator *alloc;
    LnvVec files;                      /* ScFile */
    const char *out, *header, *prefix, *current;
    uint32_t allow;                    /* LNV_SVG_LEFT_* */
    bool recolor, seen;
    uint8_t rgb[3];
} ScRun;

/* ==== Small things ============================================================================ */

static uint32_t sc_word_(const uint8_t *data, size_t at)
{
    return (uint32_t)data[at] | (uint32_t)data[at + 1u] << 8 | (uint32_t)data[at + 2u] << 16 | (uint32_t)data[at + 3u] << 24;
}

static float sc_float_(const uint8_t *data, size_t at)
{
    const uint32_t word = sc_word_(data, at);
    float f;
    memcpy(&f, &word, sizeof(f));
    return f;
}

static bool sc_letter_(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }
static char sc_low_(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

static bool sc_ends_(const char *s, const char *end)
{
    const size_t n = strlen(s), m = strlen(end);
    size_t i;
    if (n < m) return false;
    for (i = 0u; i < m; ++i) {
        if (sc_low_(s[n - m + i]) != end[i]) return false;
    }
    return true;
}

static const char *sc_base_(const char *path)
{
    const char *base = path, *c;
    for (c = path; *c != '\0'; ++c) {
        if (*c == '/' || *c == '\\') base = c + 1;
    }
    return base;
}

static char *sc_copy_(const ScRun *run, const char *s, size_t len)
{
    char *out = (char *)lnv_alloc(run->alloc, len + 1u, 1u);
    if (out == NULL) {
        fprintf(stderr, "svgc: there is no memory left\n");
        return NULL;
    }
    memcpy(out, s, len);
    out[len] = '\0';
    return out;
}

static void sc_forget_(const ScRun *run, char *s)
{
    if (s != NULL) lnv_free(run->alloc, s, strlen(s) + 1u, 1u);
}

static bool sc_read_(const ScRun *run, const char *path, char **out_data, size_t *out_size)
{
    void *data = NULL;
    const LnvResult r = lnv_fs_read_all(lnv_native_file_system(), path, run->alloc, SC_MAX_FILE, &data, out_size);
    *out_data = (char *)data;
    if (r == LNV_OK) return true;
    fprintf(stderr, "%s: error: %s\n", path, r == LNV_ERR_NOT_FOUND ? "there is no such file" : r == LNV_ERR_LIMIT_EXCEEDED ? "the file is too large" : "the file cannot be read");
    return false;
}

static bool sc_write_(const char *path, const void *data, size_t size)
{
    if (lnv_fs_write_all(path, data, size, LNV_FS_REPLACE) == LNV_OK) return true;
    fprintf(stderr, "%s: error: the file cannot be written\n", path);
    return false;
}

/* ==== Files and their names =================================================================== */

static bool sc_add_(ScRun *run, const char *path, size_t len)
{
    ScFile f;
    const char *base;
    memset(&f, 0, sizeof(f));
    f.path = sc_copy_(run, path, len);
    if (f.path == NULL) return false;
    base = sc_base_(f.path);
    f.name = sc_copy_(run, base, sc_ends_(base, ".svg") ? strlen(base) - 4u : strlen(base));
    if (f.name == NULL || lnv_vec_push(&run->files, &f) != LNV_OK) {
        sc_forget_(run, f.path);
        sc_forget_(run, f.name);
        return false;
    }
    return true;
}

/* "@list": a file with a path on each line. A command line has no room for a thousand icons. */
static bool sc_add_list_(ScRun *run, const char *path)
{
    char *text;
    size_t size, i, begin = 0u;
    bool fine = true;
    if (!sc_read_(run, path, &text, &size)) return false;
    if (size >= 3u && memcmp(text, "\xEF\xBB\xBF", 3u) == 0) begin = 3u;
    for (i = begin; i <= size && fine; ++i) {
        size_t end = i;
        if (i != size && text[i] != '\n') continue;
        if (end > begin && text[end - 1u] == '\r') --end;
        if (end > begin) fine = sc_add_(run, text + begin, end - begin);
        begin = i + 1u;
    }
    lnv_free(run->alloc, text, size + 1u, 1u);
    return fine;
}

/* "arrow-left (1).svg" with the prefix "app_icon_" is app_icon_arrow_left_1. */
static bool sc_symbol_(const ScRun *run, ScFile *f)
{
    const size_t prefix = strlen(run->prefix), len = strlen(f->name);
    size_t at = prefix, i;
    bool gap = false;
    char *s = (char *)lnv_alloc(run->alloc, prefix + len + 1u, 1u);
    char *exact;
    if (s == NULL) return false;
    memcpy(s, run->prefix, prefix);
    for (i = 0u; i < len; ++i) {
        const char c = f->name[i];
        if (!sc_letter_(c)) {
            gap = at != prefix;
            continue;
        }
        if (gap) s[at++] = '_';
        gap = false;
        s[at++] = sc_low_(c);
    }
    exact = at != prefix ? sc_copy_(run, s, at) : NULL;
    lnv_free(run->alloc, s, prefix + len + 1u, 1u);
    if (at == prefix) fprintf(stderr, "%s: error: the name of the file has no letter or digit that a function in C could be named after\n", f->path);
    f->symbol = exact;
    return exact != NULL;
}

static bool sc_name_all_(ScRun *run)
{
    uint32_t i, k;
    for (i = 0u; i < run->files.count; ++i) {
        ScFile *f = LNV_VEC_AT(&run->files, ScFile, i);
        if (strlen(f->name) > SC_MAX_NAME) {
            fprintf(stderr, "%s: error: the name of the file is too long\n", f->path);
            return false;
        }
        if (!sc_symbol_(run, f)) return false;
        for (k = 0u; k < i; ++k) {
            const ScFile *g = LNV_VEC_AT(&run->files, ScFile, k);
            if (strcmp(f->symbol, g->symbol) != 0) continue;
            fprintf(stderr, "%s: error: %s would have the same name, %s; rename one of them\n", f->path, g->path, f->symbol);
            return false;
        }
    }
    return true;
}

/* ==== One file ================================================================================ */

/* Every use of the color becomes currentColor. Not in masks: there black means hidden. */
static void sc_recolor_(SvgDoc *d, void *user)
{
    ScRun *run = (ScRun *)user;
    uint32_t i, k;
    for (i = 0u; i < d->ops.count; ++i) {
        SvgOp *op = svg_op(d, i);
        if (op->op == LNV_LNVD_MASK) i = op->path;
        if (op->op < LNV_LNVD_FILL_PATH) continue;
        if (op->paint == LNV_LNVD_PAINT_COLOR && memcmp(op->rgb, run->rgb, 3u) == 0) op->paint = LNV_LNVD_PAINT_CURRENT;
        if (op->paint == LNV_LNVD_PAINT_LINEAR || op->paint == LNV_LNVD_PAINT_RADIAL) {
            const SvgGradient *g = LNV_VEC_AT(&d->gradients, SvgGradient, op->gradient);
            for (k = 0u; k < g->stops; ++k) {
                SvgStop *s = LNV_VEC_AT(&d->stops, SvgStop, g->stop + k);
                if (memcmp(s->rgb, run->rgb, 3u) == 0) s->current = true;
            }
        }
    }
}

static void sc_look_(SvgDoc *d, void *user)
{
    ScRun *run = (ScRun *)user;
    uint32_t i;
    for (i = 0u; i < d->ops.count && d->report.left_out == 0u; ++i) {
        const SvgOp *op = svg_op(d, i);
        if (op->op < LNV_LNVD_FILL_PATH || op->paint != LNV_LNVD_PAINT_COLOR) continue;
        memcpy(run->rgb, op->rgb, 3u);
        run->seen = true;
    }
}

/* The color of --current: as SVG reads it, so by a small picture that has it. */
static bool sc_read_color_(ScRun *run)
{
    LnvSvgDesc desc = lnv_svg_desc_default();
    LnvStrBuf file;
    uint8_t *data = NULL;
    size_t size = 0u, i;
    for (i = 0u; run->current[i] != '\0'; ++i) {
        if (!sc_letter_(run->current[i]) && strchr("#(),.% -", run->current[i]) == NULL) break;
    }
    lnv_strbuf_init(&file, run->alloc);
    if (run->current[i] == '\0' && i < 64u &&
        lnv_strbuf_appendf(&file, "<svg xmlns='http://www.w3.org/2000/svg' width='1' height='1'><rect width='1' height='1' fill='%s'/></svg>", run->current) == LNV_OK) {
        desc.data = lnv_strbuf_cstr(&file);
        desc.data_size = strlen(lnv_strbuf_cstr(&file));
        if (lnv_svg_compile_(run->ctx, &desc, sc_look_, run, &data, &size, NULL) == LNV_OK) lnv_free(run->alloc, data, size, 4u);
    }
    lnv_strbuf_destroy(&file);
    if (!run->seen) fprintf(stderr, "svgc: --current %s: this is not a color; write it as in SVG: black, #1f1f1f\n", run->current);
    return run->seen;
}

/* What is wrong with a file, as compilers say it: editors and CMake find the place. False: it must not go on. */
static bool sc_say_(const ScRun *run, const char *path, const LnvSvgReport *report, bool every)
{
    const uint32_t bad = every ? report->left_out : report->left_out & ~run->allow;
    uint32_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(k_kinds); ++i) {
        if ((report->left_out >> i & 1u) == 0u || (!every && (bad >> i & 1u) == 0u)) continue;
        fprintf(stderr, "%s:%u: %s: %s: %s\n", path, (unsigned)report->lines[i], every ? "left out" : "error", k_kinds[i].name, k_kinds[i].text);
    }
    return bad == 0u;
}

static bool sc_compile_(ScRun *run, ScFile *f, LnvSvgReport *report)
{
    LnvSvgDesc desc = lnv_svg_desc_default();
    char *text;
    size_t size;
    LnvResult r;
    *report = lnv_svg_report_init();
    if (!sc_read_(run, f->path, &text, &size)) return false;
    desc.data = text;
    desc.data_size = size;
    r = lnv_svg_compile_(run->ctx, &desc, run->recolor ? sc_recolor_ : NULL, run, &f->data, &f->size, report);
    lnv_free(run->alloc, text, size + 1u, 1u);
    if (r == LNV_OK) return true;
    if (report->line != 0u) fprintf(stderr, "%s:%u:%u: error: %s\n", f->path, (unsigned)report->line, (unsigned)report->column, report->message);
    else fprintf(stderr, "%s: error: %s\n", f->path, report->message);
    return false;
}

/* ==== What is written ========================================================================= */

typedef struct ScText {
    LnvStrBuf text;
    LnvResult result;                  /* the first error: what is written then is not whole */
} ScText;

static void sc_puts_(ScText *b, const char *s)
{
    if (b->result == LNV_OK) b->result = lnv_strbuf_append_cstr(&b->text, s);
}

static void sc_putc_(ScText *b, char c)
{
    if (b->result == LNV_OK) b->result = lnv_strbuf_append_char(&b->text, c);
}

LNV_PRINTF_FORMAT(2, 3) static void sc_putf_(ScText *b, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    if (b->result == LNV_OK) b->result = lnv_strbuf_appendfv(&b->text, fmt, args);
    va_end(args);
}

/* A name in a comment or a string: only what cannot end either of them. */
static void sc_put_name_(ScText *b, const char *s, bool string)
{
    for (; *s != '\0'; ++s) {
        const unsigned char c = (unsigned char)*s;
        const bool plain = c >= 0x20u && c < 0x7Fu && c != '\\' && c != '"' && c != '?' && (string || (c != '*' && c != '/'));
        if (string && c >= 0x80u) sc_putf_(b, "\\%03o", (unsigned)c);     /* compilers disagree about what else is in a source */
        else sc_putc_(b, plain ? *s : '_');
    }
}

static void sc_put_upper_(ScText *b, const char *s)
{
    for (; *s != '\0'; ++s) sc_putc_(b, sc_letter_(*s) ? (char)(*s >= 'a' && *s <= 'z' ? *s - 'a' + 'A' : *s) : '_');
}

static void sc_put_header_(const ScRun *run, ScText *b)
{
    uint32_t i;
    sc_puts_(b, "/* Made by svgc. Do not edit: change the .svg files. */\n#ifndef SVGC_");
    sc_put_upper_(b, sc_base_(run->header));
    sc_puts_(b, "\n#define SVGC_");
    sc_put_upper_(b, sc_base_(run->header));
    sc_puts_(b, "\n\n#include \"lunivect/drawing.h\"\n\nLNV_EXTERN_C_BEGIN\n\n"
                                    "/* Each makes a new drawing, with one reference: give it back with lnv_drawing_release. What is never called is not in the\n"
                                    " * program, neither the function nor the picture. */\n");
    for (i = 0u; i < run->files.count; ++i) {
        const ScFile *f = LNV_VEC_AT(&run->files, ScFile, i);
        sc_putf_(b, "LnvResult %s(LnvContext *ctx, LnvDrawing **out_drawing);   /* ", f->symbol);
        sc_put_name_(b, f->name, false);
        sc_putf_(b, ".svg, %g x %g */\n", (double)sc_float_(f->data, LNV_LNVD_AT_WIDTH), (double)sc_float_(f->data, LNV_LNVD_AT_HEIGHT));
    }
    sc_puts_(b, "\n/* All of them: X(\"name of the file\", function) for each */\n#define ");
    sc_put_upper_(b, run->prefix);
    sc_puts_(b, "LIST(X)");
    for (i = 0u; i < run->files.count; ++i) {
        const ScFile *f = LNV_VEC_AT(&run->files, ScFile, i);
        sc_puts_(b, " \\\n    X(\"");
        sc_put_name_(b, f->name, true);
        sc_putf_(b, "\", %s)", f->symbol);
    }
    sc_puts_(b, "\n\nLNV_EXTERN_C_END\n\n#endif\n");
}

static const struct {
    uint32_t bit;
    const char *name;
} k_sc_parts[] = {{LNV_LNVD_NEEDS_FILLS, "fills"}, {LNV_LNVD_NEEDS_STROKES, "strokes"}, {LNV_LNVD_NEEDS_MASKS, "masks"}};

static void sc_put_source_(const ScRun *run, ScText *b)
{
    uint32_t i;
    size_t k;
    sc_puts_(b, "/* Made by svgc. Do not edit: change the .svg files. */\n#include \"");
    sc_puts_(b, sc_base_(run->header));      /* sc_check_header_ */
    sc_puts_(b, "\"\n");
    for (i = 0u; i < run->files.count; ++i) {
        const ScFile *f = LNV_VEC_AT(&run->files, ScFile, i);
        const uint32_t needs = sc_word_(f->data, LNV_LNVD_AT_VERSION) >> 16;
        uint32_t parts = 0u, p;
        for (p = 0u; p < LNV_ARRAY_COUNT(k_sc_parts); ++p) parts += (needs & k_sc_parts[p].bit) != 0u ? 1u : 0u;
        sc_putf_(b, "\nstatic const uint32_t %s_data[%u] = {", f->symbol, (unsigned)(f->size / 4u));
        for (k = 0u; k < f->size / 4u; ++k) sc_putf_(b, "%s0x%08xu,", k % 10u == 0u ? "\n    " : " ", (unsigned)sc_word_(f->data, k * 4u));
        sc_putf_(b, "\n};\n\nLnvResult %s(LnvContext *ctx, LnvDrawing **out_drawing)\n{\n    LnvDrawingDesc desc = lnv_drawing_desc_default();\n", f->symbol);
        if (parts != 0u) sc_putf_(b, "    const LnvDrawingPart *parts[%u];\n", (unsigned)parts);
        parts = 0u;
        for (p = 0u; p < LNV_ARRAY_COUNT(k_sc_parts); ++p) {
            if ((needs & k_sc_parts[p].bit) != 0u) sc_putf_(b, "    parts[%u] = lnv_drawing_part_%s();\n", (unsigned)parts++, k_sc_parts[p].name);
        }
        if (parts != 0u) sc_putf_(b, "    desc.parts = parts;\n    desc.part_count = %uu;\n", (unsigned)parts);
        sc_putf_(b, "    desc.data = %s_data;\n    desc.data_size = sizeof(%s_data);\n    desc.borrow = true;\n    return lnv_drawing_create(ctx, &desc, out_drawing);\n}\n", f->symbol, f->symbol);
    }
}

/* ==== The commands ============================================================================ */

/* The name of the header goes into an #include, where nothing can be escaped. lnv_add_svg has the same rule. */
static bool sc_check_header_(const char *path)
{
    const char *name = sc_base_(path), *s;
    bool right = strlen(name) > 2u && sc_ends_(name, ".h");
    for (s = name; *s != '\0'; ++s) {
        if (!sc_letter_(*s) && *s != '_' && *s != '.' && *s != '-') right = false;
    }
    if (!right) fprintf(stderr, "svgc build: --header %s: a name like icons.h, of A-Z a-z 0-9 _ . -\n", path);
    return right;
}

static int sc_build_(ScRun *run)
{
    const bool one = run->out != NULL && sc_ends_(run->out, ".lnvd");
    ScText text;
    uint32_t i;
    bool fine = true, lacking = false;
    if (run->out == NULL || run->files.count == 0u || (one ? run->header != NULL || run->files.count != 1u : run->header == NULL)) {
        fprintf(stderr, "svgc build: it needs .svg files, -o icons.c and --header icons.h; or one .svg file and -o picture.lnvd\n");
        return SC_USAGE;
    }
    if (run->header != NULL && !sc_check_header_(run->header)) return SC_USAGE;
    if (run->current != NULL && !sc_read_color_(run)) return SC_USAGE;
    run->recolor = run->current != NULL;
    if (!one && !sc_name_all_(run)) return SC_LEFT_OUT;
    for (i = 0u; i < run->files.count; ++i) {       /* all of them, so that everything that is wrong is said at once */
        ScFile *f = LNV_VEC_AT(&run->files, ScFile, i);
        LnvSvgReport report;
        if (!sc_compile_(run, f, &report)) fine = false;
        else if (!sc_say_(run, f->path, &report, false)) lacking = true;
        else if (run->recolor && (sc_word_(f->data, LNV_LNVD_AT_FLAGS) & 1u) == 0u) fprintf(stderr, "%s: warning: nothing in it is %s: its colors stay as they are\n", f->path, run->current);
    }
    if (lacking) fprintf(stderr, "svgc: nothing is written. What may be missing in the picture is allowed with --allow, for example --allow text,filter\n");
    if (!fine || lacking) return SC_LEFT_OUT;
    if (one) return sc_write_(run->out, LNV_VEC_AT(&run->files, ScFile, 0u)->data, LNV_VEC_AT(&run->files, ScFile, 0u)->size) ? SC_FINE : SC_USAGE;
    for (i = 0u; i < 2u && fine; ++i) {
        lnv_strbuf_init(&text.text, run->alloc);
        text.result = LNV_OK;
        if (i == 0u) sc_put_source_(run, &text);
        else sc_put_header_(run, &text);
        if (text.result != LNV_OK) {
            fprintf(stderr, "svgc: there is no memory left\n");
            fine = false;
        } else {
            fine = sc_write_(i == 0u ? run->out : run->header, lnv_strbuf_cstr(&text.text), text.text.len);
        }
        lnv_strbuf_destroy(&text.text);
    }
    return fine ? SC_FINE : SC_USAGE;
}

static int sc_check_(ScRun *run)
{
    uint32_t i, whole = 0u, partly = 0u;
    for (i = 0u; i < run->files.count; ++i) {
        ScFile *f = LNV_VEC_AT(&run->files, ScFile, i);
        LnvSvgReport report;
        if (!sc_compile_(run, f, &report)) continue;
        (void)sc_say_(run, f->path, &report, true);
        if (report.left_out == 0u) ++whole;
        else ++partly;
    }
    printf("%u files: %u whole, %u with something left out, %u not read\n", (unsigned)run->files.count, (unsigned)whole, (unsigned)partly, (unsigned)(run->files.count - whole - partly));
    return whole == run->files.count ? SC_FINE : SC_LEFT_OUT;
}

/* The commands of a drawing. A file may say anything: it ends where the data does. */
static uint32_t sc_commands_(const uint8_t *data, size_t size)
{
    uint32_t words = sc_word_(data, LNV_LNVD_AT_COUNTS), count = 0u;
    uint64_t at = LNV_LNVD_HEADER_SIZE + (uint64_t)sc_word_(data, LNV_LNVD_AT_COUNTS + 4u) * 8u + (uint64_t)sc_word_(data, LNV_LNVD_AT_COUNTS + 12u) * 8u +
                  (uint64_t)sc_word_(data, LNV_LNVD_AT_COUNTS + 16u) * 4u;
    while (words != 0u && at + 4u <= size) {
        const uint32_t n = sc_word_(data, (size_t)at) >> 8;
        if (n == 0u || n > words) break;
        words -= n;
        at += (uint64_t)n * 4u;
        ++count;
    }
    return count;
}

static int sc_info_(ScRun *run)
{
    uint32_t i;
    int code = SC_FINE;
    for (i = 0u; i < run->files.count; ++i) {
        ScFile *f = LNV_VEC_AT(&run->files, ScFile, i);
        LnvSvgReport report = lnv_svg_report_init();
        uint32_t needs;
        if (sc_ends_(f->path, ".lnvd")) {
            char *data;
            if (!sc_read_(run, f->path, &data, &f->size)) {
                code = SC_LEFT_OUT;
                continue;
            }
            f->data = (uint8_t *)lnv_alloc(run->alloc, f->size != 0u ? f->size : 1u, 4u);
            if (f->data != NULL) memcpy(f->data, data, f->size);
            lnv_free(run->alloc, data, f->size + 1u, 1u);
            if (f->data == NULL) return SC_USAGE;
            if (f->size < LNV_LNVD_HEADER_SIZE || sc_word_(f->data, 0u) != LNV_LNVD_MAGIC || (sc_word_(f->data, LNV_LNVD_AT_VERSION) & 0xFFFFu) != LNV_LNVD_VERSION ||
                sc_word_(f->data, LNV_LNVD_AT_SIZE) != f->size) {
                fprintf(stderr, "%s: error: this is not a drawing of this version\n", f->path);
                code = SC_LEFT_OUT;
                continue;
            }
        } else if (!sc_compile_(run, f, &report)) {
            code = SC_LEFT_OUT;
            continue;
        }
        needs = sc_word_(f->data, LNV_LNVD_AT_VERSION) >> 16;
        printf("%s: %g x %g, %u bytes, %u commands, %u points, %u gradient stops%s%s%s%s\n", f->path, (double)sc_float_(f->data, LNV_LNVD_AT_WIDTH), (double)sc_float_(f->data, LNV_LNVD_AT_HEIGHT),
               (unsigned)f->size, (unsigned)sc_commands_(f->data, f->size), (unsigned)sc_word_(f->data, LNV_LNVD_AT_COUNTS + 4u), (unsigned)sc_word_(f->data, LNV_LNVD_AT_COUNTS + 12u),
               (needs & LNV_LNVD_NEEDS_FILLS) != 0u ? ", needs fills" : "", (needs & LNV_LNVD_NEEDS_STROKES) != 0u ? ", needs strokes" : "", (needs & LNV_LNVD_NEEDS_MASKS) != 0u ? ", needs masks" : "",
               (sc_word_(f->data, LNV_LNVD_AT_FLAGS) & 1u) != 0u ? ", currentColor" : "");
    }
    return code;
}

static bool sc_allow_(ScRun *run, const char *list)
{
    while (*list != '\0') {
        const size_t len = strcspn(list, ",");
        uint32_t i;
        for (i = 0u; i < LNV_ARRAY_COUNT(k_kinds); ++i) {
            if (strlen(k_kinds[i].name) == len && memcmp(k_kinds[i].name, list, len) == 0) break;
        }
        if (i < LNV_ARRAY_COUNT(k_kinds)) {
            run->allow |= 1u << i;
        } else if (len == 3u && memcmp(list, "all", 3u) == 0) {
            run->allow = ~0u;
        } else {
            fprintf(stderr, "svgc: --allow %.*s: there is no such thing; it can be all or", (int)len, list);
            for (i = 0u; i < LNV_ARRAY_COUNT(k_kinds); ++i) fprintf(stderr, " %s", k_kinds[i].name);
            fprintf(stderr, "\n");
            return false;
        }
        list += len;
        if (*list == ',') ++list;
    }
    return true;
}

static bool sc_prefix_fits_(const char *s)
{
    size_t i;
    for (i = 0u; s[i] != '\0'; ++i) {
        if (!sc_letter_(s[i]) && s[i] != '_') return false;
    }
    return i != 0u && i <= SC_MAX_NAME && !(s[0] >= '0' && s[0] <= '9');
}

static int sc_usage_(FILE *to)
{
    fprintf(to, "svgc turns .svg files into data that a program carries (Lunivect %d.%d.%d)\n\n"
                "  svgc build FILE.svg... -o icons.c --header icons.h [--prefix app_icon_] [--current black] [--allow text,filter]\n"
                "  svgc build FILE.svg -o picture.lnvd [--current black] [--allow ...]\n"
                "  svgc check FILE.svg...              what would be left out, and where\n"
                "  svgc info  FILE.svg|FILE.lnvd...    how large it is and what it needs\n\n"
                "  --prefix NAME    what the functions begin with (svg_ if it is not given)\n"
                "  --current COLOR  whatever has this color gets the color of the text instead\n"
                "  --allow LIST     what may be left out: all, or some of text filter image external animation script pattern marker\n"
                "                   style gradient blend broken\n"
                "  @LIST            a file with one path on each line, instead of files\n\n"
                "It returns 0, or 1 if a picture is not whole or not readable, or 2 if it was called in a wrong way.\n",
            LNV_VERSION_MAJOR, LNV_VERSION_MINOR, LNV_VERSION_PATCH);
    return to == stdout ? SC_FINE : SC_USAGE;
}

static int sc_run_(ScRun *run, int argc, char **argv)
{
    const char *command = argc > 1 ? argv[1] : "";
    const bool build = strcmp(command, "build") == 0;
    int i;
    if (strcmp(command, "--help") == 0 || strcmp(command, "-h") == 0) return sc_usage_(stdout);
    if (strcmp(command, "--version") == 0) {
        printf("svgc %d.%d.%d\n", LNV_VERSION_MAJOR, LNV_VERSION_MINOR, LNV_VERSION_PATCH);
        return SC_FINE;
    }
    if (!build && strcmp(command, "check") != 0 && strcmp(command, "info") != 0) return sc_usage_(stderr);
    for (i = 2; i < argc; ++i) {
        const char *a = argv[i];
        const char **to = !build ? NULL : strcmp(a, "-o") == 0 ? &run->out : strcmp(a, "--header") == 0 ? &run->header : strcmp(a, "--prefix") == 0 ? &run->prefix : strcmp(a, "--current") == 0 ? &run->current : NULL;
        const bool allow = build && strcmp(a, "--allow") == 0;
        if (to != NULL || allow) {
            if (++i == argc) {
                fprintf(stderr, "svgc: something is missing after %s\n", a);
                return SC_USAGE;
            }
            if (allow && !sc_allow_(run, argv[i])) return SC_USAGE;
            if (to != NULL) *to = argv[i];
        } else if (a[0] == '-') {
            fprintf(stderr, "svgc: %s has no option %s\n", command, a);
            return SC_USAGE;
        } else if (!(a[0] == '@' ? sc_add_list_(run, a + 1) : sc_add_(run, a, strlen(a)))) {
            return SC_USAGE;
        }
    }
    if (!sc_prefix_fits_(run->prefix)) {
        fprintf(stderr, "svgc: --prefix %s: it has to begin with a letter, and to have only letters, digits and _\n", run->prefix);
        return SC_USAGE;
    }
    if (build) return sc_build_(run);
    if (run->files.count == 0u) {
        fprintf(stderr, "svgc %s: of which files?\n", command);
        return SC_USAGE;
    }
    return strcmp(command, "check") == 0 ? sc_check_(run) : sc_info_(run);
}

/* Errors are said once, with the name of the file. */
static void sc_quiet_(void *user, const LnvLogRecord *record)
{
    LNV_UNUSED(user);
    LNV_UNUSED(record);
}

static int sc_main_(int argc, char **argv)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvLogSink quiet = lnv_log_sink_init();
    ScRun run;
    uint32_t i;
    int code;
    memset(&run, 0, sizeof(run));
    run.prefix = "svg_";
    quiet.write = sc_quiet_;
    cd.log = &quiet;
    if (lnv_context_create(&cd, &run.ctx) != LNV_OK) return SC_USAGE;
    run.alloc = lnv_context_allocator(run.ctx);
    lnv_vec_init(&run.files, run.alloc, sizeof(ScFile), LNV_ALIGNOF(ScFile));
    code = sc_run_(&run, argc, argv);
    for (i = 0u; i < run.files.count; ++i) {
        ScFile *f = LNV_VEC_AT(&run.files, ScFile, i);
        if (f->data != NULL) lnv_free(run.alloc, f->data, f->size != 0u ? f->size : 1u, 4u);
        sc_forget_(&run, f->path);
        sc_forget_(&run, f->name);
        sc_forget_(&run, f->symbol);
    }
    lnv_vec_destroy(&run.files);
    lnv_context_destroy(run.ctx);
    return code;
}

#if defined(_WIN32)
/* A folder may have a name that the code page of this computer has no letters for. */
int main(void)
{
    int argc = 0, i, code = SC_USAGE;
    wchar_t **wide = CommandLineToArgvW(GetCommandLineW(), &argc);
    char **argv = wide != NULL ? (char **)calloc((size_t)argc + 1u, sizeof(char *)) : NULL;
    if (argv != NULL) {
        for (i = 0; i < argc; ++i) {
            const int n = WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, NULL, 0, NULL, NULL);
            argv[i] = n > 0 ? (char *)malloc((size_t)n) : NULL;
            if (argv[i] == NULL || WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, argv[i], n, NULL, NULL) != n) break;
        }
        if (i == argc) code = sc_main_(argc, argv);
        for (i = 0; i < argc; ++i) free(argv[i]);
        free(argv);
    }
    if (wide != NULL) (void)LocalFree(wide);
    return code;
}
#else
int main(int argc, char **argv) { return sc_main_(argc, argv); }
#endif
