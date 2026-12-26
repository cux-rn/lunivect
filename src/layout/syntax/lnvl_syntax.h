/*
 * Lunivect Layout Syntax - .lnvl v1 lexer, LL(2) parser, lossless green/red CST,
 * incremental parsing, zero-copy AST views, and CST formatter (T3-LAY-01, RFC-0015, ADR-0006).
 * SPDX-License-Identifier: MIT
 *
 * Depends ONLY on Lunivect::Core (enforced by tools/checks/modules.json).
 * Shared by runtime loader, layoutc, future lnvl-ls (LSP), and Studio.
 */
#ifndef LUNIVECT_LAYOUT_SYNTAX_H
#define LUNIVECT_LAYOUT_SYNTAX_H

#include "lunivect/core.h"

#include <stddef.h>
#include <stdint.h>

LNV_EXTERN_C_BEGIN

/* ==== Hard Security & Stability Limits (RFC-0015 & 07-memory-and-lifetime.md §6) ============= */

#define LNVL_MAX_FILE_BYTES    (16u * 1024u * 1024u) /* 16 MiB untrusted source limit */
#define LNVL_MAX_NESTING_DEPTH 256u                  /* hard recursion guard against stack overflow */
#define LNVL_MAX_NODE_COUNT    65536u                /* hard CST node cap */
#define LNVL_MAX_DIAGNOSTICS   256u                  /* capped diagnostics per parse */

/* ==== Parse Flags ============================================================================ */

typedef uint32_t LnvlParseFlags;
#define LNVL_PARSE_DEFAULT 0u
#define LNVL_PARSE_FAST    0x1u /* omit trivia nodes from CST (for release text loading; print() still lossless only when 0) */

/* ==== String Slice & Byte Range ============================================================== */

typedef struct LnvlStr {
    const char *data; /* NOT necessarily NUL-terminated */
    uint32_t    len;
} LnvlStr;

typedef struct LnvlRange {
    uint32_t offset;
    uint32_t length;
} LnvlRange;

LNV_INLINE LnvlRange lnvl_range_make_(uint32_t offset, uint32_t length)
{
    LnvlRange r;
    r.offset = offset;
    r.length = length;
    return r;
}

/* ==== Diagnostics (LNVL1xxx / LNVL2xxx / LNVL6001; RFC-0015 §7.2) ============================ */

typedef uint32_t LnvlDiagSeverity;
#define LNVL_DIAG_INFO    0u
#define LNVL_DIAG_WARNING 1u
#define LNVL_DIAG_ERROR   2u

typedef struct LnvlDiag {
    char             code[12];    /* e.g. "LNVL1001", "LNVL2008", "LNVL6001" */
    LnvlDiagSeverity severity;
    uint32_t         offset;
    uint32_t         length;
    uint32_t         start_line;  /* 1-based */
    uint32_t         start_col;   /* 1-based byte column */
    uint32_t         end_line;    /* 1-based */
    uint32_t         end_col;     /* 1-based byte column */
    char             message[192];
    char             hint[160];
} LnvlDiag;

/* ==== Token Kinds ============================================================================ */

typedef uint16_t LnvlTokenKind;
#define LNVL_TOK_EOF            0u
/* Trivia tokens (preserved in lossless CST) */
#define LNVL_TOK_BOM            1u
#define LNVL_TOK_WS             2u
#define LNVL_TOK_NEWLINE        3u
#define LNVL_TOK_COMMENT        4u
#define LNVL_TOK_VERSION_PRAGMA 5u
/* Punctuation */
#define LNVL_TOK_LBRACE         6u  /* { */
#define LNVL_TOK_RBRACE         7u  /* } */
#define LNVL_TOK_LBRACKET       8u  /* [ */
#define LNVL_TOK_RBRACKET       9u  /* ] */
#define LNVL_TOK_LPAREN         10u /* ( */
#define LNVL_TOK_RPAREN         11u /* ) */
#define LNVL_TOK_EQ             12u /* = */
#define LNVL_TOK_COMMA          13u /* , */
#define LNVL_TOK_SEMI           14u /* ; */
#define LNVL_TOK_DOT            15u /* . */
#define LNVL_TOK_MINUS          16u /* - */
/* Identifiers, keywords, literals */
#define LNVL_TOK_IDENT          17u
#define LNVL_TOK_INTRINSIC      18u /* bind | res | theme | tr | cmd | param | style */
#define LNVL_TOK_KW_RETURN      19u
#define LNVL_TOK_KW_TRUE        20u
#define LNVL_TOK_KW_FALSE       21u
#define LNVL_TOK_KW_NIL         22u
#define LNVL_TOK_KW_RESERVED    23u /* other Lua reserved words (and, if, function, ...) */
#define LNVL_TOK_STRING         24u /* short or long string */
#define LNVL_TOK_NUMBER         25u /* decimal or hex number */
#define LNVL_TOK_ERROR          26u /* invalid UTF-8 / unexpected byte / malformed token */

typedef uint16_t LnvlIntrinsicKind;
#define LNVL_INTRINSIC_NONE  0u
#define LNVL_INTRINSIC_BIND  1u
#define LNVL_INTRINSIC_RES   2u
#define LNVL_INTRINSIC_THEME 3u
#define LNVL_INTRINSIC_TR    4u
#define LNVL_INTRINSIC_CMD   5u
#define LNVL_INTRINSIC_PARAM 6u
#define LNVL_INTRINSIC_STYLE 7u

LNV_INLINE bool lnvl_token_is_trivia(LnvlTokenKind k)
{
    return k >= LNVL_TOK_BOM && k <= LNVL_TOK_VERSION_PRAGMA;
}

typedef struct LnvlToken {
    LnvlTokenKind     kind;
    LnvlIntrinsicKind intrinsic_kind; /* non-zero iff kind == LNVL_TOK_INTRINSIC */
    uint32_t          offset;
    uint32_t          length;
    uint32_t          flags;          /* bit 0: has_error; bit 1: is_long_string; bit 2: is_hex_number */
} LnvlToken;

#define LNVL_TOK_FLAG_ERROR       0x1u
#define LNVL_TOK_FLAG_LONG_STRING 0x2u
#define LNVL_TOK_FLAG_HEX_NUMBER  0x4u

/* Internal green-node summary flags stored in high byte of LnvlGreenNode::token_flags. */
#define LNVL_GREEN_FLAG_HAS_ERROR     0x0100u
#define LNVL_GREEN_FLAG_FOREIGN_CHILD 0x0200u

/* ==== Green / Red CST Types ================================================================== */

typedef uint16_t LnvlCstKind;
#define LNVL_CST_TOKEN       0u
#define LNVL_CST_DOCUMENT    1u
#define LNVL_CST_NODE        2u
#define LNVL_CST_TYPE_NAME   3u
#define LNVL_CST_FIELD       4u
#define LNVL_CST_VALUE_TABLE 5u
#define LNVL_CST_INTRINSIC   6u
#define LNVL_CST_LITERAL     7u
#define LNVL_CST_ERROR       8u

/* Immutable Green Node (Roslyn / rust-analyzer architecture):
 * Contains NO absolute offset and NO parent pointer so subtrees are immutable, hashable,
 * and directly shareable across incremental parse versions via refcounted arena ownership. */
typedef struct LnvlGreenNode {
    LnvlCstKind                    kind;
    LnvlTokenKind                  token_kind;          /* valid when kind == LNVL_CST_TOKEN */
    LnvlIntrinsicKind              intrinsic_kind;      /* valid for intrinsic tokens/nodes */
    uint16_t                       token_flags;         /* low byte: LNVL_TOK_FLAG_*; high byte: LNVL_GREEN_FLAG_* */
    uint32_t                       text_len;            /* exact byte length spanned by this subtree */
    uint64_t                       hash;                /* FNV-1a 64-bit structural + byte hash */
    uint32_t                       child_count;         /* 0 for token leaves */
    uint32_t                       total_green_count;   /* total green nodes in subtree (including self) */
    uint32_t                       subtree_reuse_nodes; /* count of NODE/VALUE_TABLE in subtree */
    uint32_t                       owner_store_id;      /* unique ID of owning LnvlGreenStore_ */
    uint16_t                       subtree_brace_height;/* max nested NODE/VALUE_TABLE height in subtree */
    const struct LnvlGreenNode   **children;            /* child_count pointers (owned by green store) */
    const char                    *token_text;          /* leaf byte slice (owned by green store; len == text_len) */
} LnvlGreenNode;

/* Parsed CST document (owns root green tree + refcounted green arenas + diagnostics + line table). */
typedef struct LnvlCst LnvlCst;

/* Lightweight on-demand Red Node cursor (green pointer + absolute byte offset + parent index). */
typedef struct LnvlRedNode {
    const LnvlCst       *cst;
    const LnvlGreenNode *green;
    uint32_t             offset;
    uint32_t             index;      /* index in cst red table, or UINT32_MAX if null */
    uint32_t             parent_idx; /* UINT32_MAX for document root */
} LnvlRedNode;

/* ==== Single-Edit Descriptor for Incremental Parsing ========================================= */

typedef struct LnvlTextEdit {
    uint32_t    offset;
    uint32_t    old_len;
    const char *new_text;
    uint32_t    new_len;
} LnvlTextEdit;

typedef struct LnvlIncrementalStats {
    uint32_t lex_reused_prefix_tokens;
    uint32_t lex_reused_suffix_tokens;
    uint32_t cst_reused_green_nodes;
} LnvlIncrementalStats;

/* ==== Lexer & String Utilities (lnvl_lexer.c) ================================================ */

typedef struct LnvlLexResult {
    LnvlToken *tokens;
    uint32_t   count;
    LnvlDiag  *diags;
    uint32_t   diag_count;
    uint32_t   version_major; /* 0 = omitted, else parsed version integer */
    bool       has_version_pragma;
} LnvlLexResult;

LnvResult lnvl_lex(const LnvAllocator *alloc, const char *src, size_t len, LnvlLexResult *out);
void      lnvl_lex_result_destroy(const LnvAllocator *alloc, LnvlLexResult *res);

/* Decode a valid .lnvl short or long string token into a newly allocated NUL-terminated UTF-8 buffer. */
LnvResult lnvl_unescape_string(const LnvAllocator *alloc, LnvlStr raw_token,
                               char **out_utf8, size_t *out_len);

/* Parse a .lnvl numeric literal token (optional leading '-' + decimal/hex) into double/int64. */
bool      lnvl_parse_number_i64(LnvlStr text, bool negate, int64_t *out_val);
bool      lnvl_parse_number_f64(LnvlStr text, bool negate, double *out_val);

/* ==== Parser & Incremental Reparsing (lnvl_parser.c) ========================================= */

LnvResult lnvl_parse(const LnvAllocator *alloc, const char *src, size_t len,
                     LnvlParseFlags flags, LnvlCst **out_cst);

LnvResult lnvl_parse_incremental(const LnvlCst *old_cst, const LnvlTextEdit *edit,
                                 LnvlParseFlags flags, LnvlCst **out_new_cst,
                                 LnvlIncrementalStats *out_stats);

void      lnvl_cst_destroy(LnvlCst *cst);

/* CST queries & diagnostics */
const LnvlGreenNode *lnvl_cst_green_root(const LnvlCst *cst);
LnvlStr              lnvl_cst_source(const LnvlCst *cst);
uint32_t             lnvl_cst_diag_count(const LnvlCst *cst);
const LnvlDiag      *lnvl_cst_diag(const LnvlCst *cst, uint32_t index);
bool                 lnvl_cst_has_errors(const LnvlCst *cst);
uint32_t             lnvl_cst_version_major(const LnvlCst *cst);
bool                 lnvl_cst_has_version_pragma(const LnvlCst *cst);
void                 lnvl_cst_offset_to_line_col(const LnvlCst *cst, uint32_t offset,
                                                 uint32_t *out_line, uint32_t *out_col);

/* Lossless round-trip print: print(parse(text)) == text byte-for-byte when LNVL_PARSE_FAST is not set. */
LnvResult lnvl_cst_print(const LnvlCst *cst, const LnvAllocator *alloc,
                         char **out_buf, size_t *out_len);

/* ==== Red Tree & Zero-Copy Typed AST Views (lnvl_ast.c; 02-compiler-pipeline.md §5) ========== */

LnvlRedNode lnvl_cst_red_root(const LnvlCst *cst);
uint32_t    lnvl_red_child_count(LnvlRedNode node);
LnvlRedNode lnvl_red_child(LnvlRedNode node, uint32_t index);
LnvlRedNode lnvl_red_parent(LnvlRedNode node);
LnvlRange   lnvl_red_range(LnvlRedNode node);
LnvlStr     lnvl_red_text(LnvlRedNode node);
bool        lnvl_red_is_null(LnvlRedNode node);

typedef struct LnvlNodeView      { const LnvlCst *cst; uint32_t index; } LnvlNodeView;
typedef struct LnvlFieldView     { const LnvlCst *cst; uint32_t index; } LnvlFieldView;
typedef struct LnvlValueView     { const LnvlCst *cst; uint32_t index; } LnvlValueView;
typedef struct LnvlTableView     { const LnvlCst *cst; uint32_t index; } LnvlTableView;
typedef struct LnvlIntrinsicView { const LnvlCst *cst; uint32_t index; } LnvlIntrinsicView;

typedef uint32_t LnvlValueKind;
#define LNVL_VAL_NONE      0u
#define LNVL_VAL_STRING    1u
#define LNVL_VAL_NUMBER    2u
#define LNVL_VAL_BOOL      3u
#define LNVL_VAL_NIL       4u
#define LNVL_VAL_NODE      5u
#define LNVL_VAL_TABLE     6u
#define LNVL_VAL_INTRINSIC 7u
#define LNVL_VAL_ERROR     8u

LnvlNodeView      lnvl_cst_root_node(const LnvlCst *cst);
bool              lnvl_node_is_null(LnvlNodeView n);
LnvlRedNode       lnvl_node_as_red(LnvlNodeView n);
LnvlNodeView      lnvl_red_as_node(LnvlRedNode r);
LnvlFieldView     lnvl_red_as_field(LnvlRedNode r);
LnvlRange         lnvl_node_range(LnvlNodeView n);
LnvlStr           lnvl_node_type_name(LnvlNodeView n);
uint32_t          lnvl_node_field_count(LnvlNodeView n);
LnvlFieldView     lnvl_node_field(LnvlNodeView n, uint32_t i);
uint32_t          lnvl_node_child_count(LnvlNodeView n);
LnvlNodeView      lnvl_node_child(LnvlNodeView n, uint32_t i);

bool              lnvl_field_is_null(LnvlFieldView f);
LnvlRange         lnvl_field_range(LnvlFieldView f);
LnvlStr           lnvl_field_key(LnvlFieldView f, bool *out_is_bracketed);
LnvlValueView     lnvl_field_value(LnvlFieldView f);

LnvlValueKind     lnvl_value_kind(LnvlValueView v);
LnvlRange         lnvl_value_range(LnvlValueView v);
LnvlStr           lnvl_value_text(LnvlValueView v);
bool              lnvl_value_is_negative_number(LnvlValueView v);
bool              lnvl_value_bool(LnvlValueView v);
LnvlNodeView      lnvl_value_as_node(LnvlValueView v);
LnvlTableView     lnvl_value_as_table(LnvlValueView v);
LnvlIntrinsicView lnvl_value_as_intrinsic(LnvlValueView v);

uint32_t          lnvl_table_item_count(LnvlTableView t);
bool              lnvl_table_item_is_field(LnvlTableView t, uint32_t i);
LnvlFieldView     lnvl_table_item_as_field(LnvlTableView t, uint32_t i);
LnvlValueView     lnvl_table_item_as_value(LnvlTableView t, uint32_t i);

LnvlIntrinsicKind lnvl_intrinsic_kind(LnvlIntrinsicView iv);
LnvlStr           lnvl_intrinsic_name(LnvlIntrinsicView iv);
uint32_t          lnvl_intrinsic_arg_count(LnvlIntrinsicView iv);
LnvlValueView     lnvl_intrinsic_arg(LnvlIntrinsicView iv, uint32_t i);

/* ==== Lossless Comment-Preserving CST Formatter (lnvl_format.c) ============================== */

typedef struct LnvlFormatOptions {
    uint32_t indent_width;         /* default 4 */
    bool     prefer_semicolon;     /* default true (canonical ';' separator) */
    bool     preserve_local_style; /* infer indent width & separator style from document */
} LnvlFormatOptions;

LNV_INLINE LnvlFormatOptions lnvl_format_options_default(void)
{
    LnvlFormatOptions o;
    o.indent_width = 4u;
    o.prefer_semicolon = true;
    o.preserve_local_style = false;
    return o;
}

/* Format a parsed CST while preserving all comments, BOM, version pragma, and token text.
 * If the CST contains syntax errors, copies the original source unmodified and returns LNV_OK. */
LnvResult lnvl_format_cst(const LnvlCst *cst, const LnvlFormatOptions *opts,
                          const LnvAllocator *alloc, char **out_buf, size_t *out_len);

/* What the lexer makes of a word of letters, digits and '_': LNVL_TOK_IDENT, LNVL_TOK_INTRINSIC or LNVL_TOK_KW_*. */
LnvlTokenKind lnvl_word_kind(const char *word, uint32_t len);

LNV_EXTERN_C_END

#endif /* LUNIVECT_LAYOUT_SYNTAX_H */
