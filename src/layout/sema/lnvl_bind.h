/*
 * Lunivect Layout Sema - binding expression sub-parser, bounded bytecode compiler,
 * static bytecode verifier, and locale-independent formatting helpers (T3-LAY-02, RFC-0015 §3).
 * SPDX-License-Identifier: MIT
 *
 * Depends ONLY on Lunivect::Core and src/layout/syntax/.
 */
#ifndef LUNIVECT_LAYOUT_BIND_H
#define LUNIVECT_LAYOUT_BIND_H

#include "lunivect/core.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

LNV_EXTERN_C_BEGIN

/* Hard limits (RFC-0015 §3.3 & §6.1, 07-memory-and-lifetime.md §6) */
#define LNVL_BIND_MAX_EXPR_BYTES   4096u
#define LNVL_BIND_MAX_EXPR_AST     512u
#define LNVL_BIND_MAX_BYTECODE     2048u
#define LNVL_BIND_MAX_DEPS         64u
#define LNVL_BIND_MAX_VM_STEPS     10000u
#define LNVL_BIND_MAX_VM_STACK     64u
#define LNVL_BIND_MAX_STRING_BYTES 65536u
#define LNVL_BIND_MAX_PATH_BYTES   256u
#define LNVL_BIND_MAX_PATH_SEGS    16u

/* Binding modes (RFC-0015 §2.4) */
typedef uint8_t LnvlBindMode;
#define LNVL_BIND_MODE_ONEWAY  0u
#define LNVL_BIND_MODE_TWOWAY  1u
#define LNVL_BIND_MODE_ONETIME 2u

/* Bounded stack-machine bytecode opcodes (RFC-0015 §3.3; specs/lnvlb-format.md) */
#define LNVL_OP_PUSH_NULL    0x01u /* 0 bytes; stack +1 */
#define LNVL_OP_PUSH_BOOL    0x02u /* 1 byte (0|1); stack +1 */
#define LNVL_OP_PUSH_I64     0x03u /* u16 LE i64_const idx; stack +1 */
#define LNVL_OP_PUSH_F64     0x04u /* u16 LE f64_const idx; stack +1 */
#define LNVL_OP_PUSH_STR     0x05u /* u16 LE str_const idx; stack +1 */
#define LNVL_OP_DUP          0x06u /* 0 bytes; stack +1 (for short-circuit and/or) */
#define LNVL_OP_POP          0x07u /* 0 bytes; stack -1 */
#define LNVL_OP_LOAD_PATH    0x10u /* u16 LE dep_path idx; stack +1 */
#define LNVL_OP_LOAD_INDEX   0x11u /* 0 bytes (Repeat row index); stack +1 */
#define LNVL_OP_LOAD_PARAM   0x12u /* u16 LE component param slot; stack +1 */
#define LNVL_OP_INDEX_GET    0x13u /* u16 LE suffix_str_idx ("" if none); pops index + base_path_str -> model lookup P[i]S; stack -1 */
#define LNVL_OP_ADD          0x20u /* 0 bytes; stack -1 */
#define LNVL_OP_SUB          0x21u /* 0 bytes; stack -1 */
#define LNVL_OP_MUL          0x22u /* 0 bytes; stack -1 */
#define LNVL_OP_DIV          0x23u /* 0 bytes; stack -1 */
#define LNVL_OP_MOD          0x24u /* 0 bytes; stack -1 */
#define LNVL_OP_NEG          0x25u /* 0 bytes; stack  0 */
#define LNVL_OP_CONCAT       0x26u /* 0 bytes; stack -1 */
#define LNVL_OP_EQ           0x30u /* 0 bytes; stack -1 */
#define LNVL_OP_NE           0x31u /* 0 bytes; stack -1 */
#define LNVL_OP_LT           0x32u /* 0 bytes; stack -1 */
#define LNVL_OP_LE           0x33u /* 0 bytes; stack -1 */
#define LNVL_OP_GT           0x34u /* 0 bytes; stack -1 */
#define LNVL_OP_GE           0x35u /* 0 bytes; stack -1 */
#define LNVL_OP_NOT          0x36u /* 0 bytes; stack  0 */
#define LNVL_OP_JMP          0x40u /* u16 LE target pc; stack 0 */
#define LNVL_OP_JMP_IF_FALSE 0x41u /* u16 LE target pc; pops cond (stack -1) */
#define LNVL_OP_JMP_IF_TRUE  0x42u /* u16 LE target pc; pops cond (stack -1) */
#define LNVL_OP_CALL         0x50u /* u8 func_id + u8 argc; stack -(argc) + 1 */
#define LNVL_OP_RET          0xFFu /* 0 bytes; returns top of stack (height must be 1) */

/* Whitelisted pure function IDs (RFC-0015 §3.2) */
#define LNVL_BFN_IF     0u /* compiled inline as JMP_IF_FALSE + JMP; not emitted in OP_CALL */
#define LNVL_BFN_FMT    1u /* 1..17 args */
#define LNVL_BFN_LEN    2u /* 1 arg */
#define LNVL_BFN_UPPER  3u /* 1 arg */
#define LNVL_BFN_LOWER  4u /* 1 arg */
#define LNVL_BFN_TRIM   5u /* 1 arg */
#define LNVL_BFN_CLAMP  6u /* 3 args */
#define LNVL_BFN_MIN    7u /* 2 args */
#define LNVL_BFN_MAX    8u /* 2 args */
#define LNVL_BFN_ROUND  9u /* 1 arg */
#define LNVL_BFN_FLOOR 10u /* 1 arg */
#define LNVL_BFN_CEIL  11u /* 1 arg */
#define LNVL_BFN_TIME  12u /* 1 arg */
#define LNVL_BFN_BYTES 13u /* 1 arg */
#define LNVL_BFN_COUNT 14u

typedef struct LnvlBindProg {
    uint8_t  *code;
    uint32_t  code_len;
    int64_t  *i64_consts;
    uint32_t  i64_count;
    double   *f64_consts;
    uint32_t  f64_count;
    char    **str_consts;      /* NUL-terminated UTF-8 */
    uint32_t *str_lens;
    uint32_t  str_count;
    char    **dep_paths;       /* resolved static model paths (with dataContext / item prefix) */
    uint32_t  dep_count;
    uint16_t  max_stack;       /* statically verified <= LNVL_BIND_MAX_VM_STACK */
    bool      is_pure_path;    /* true iff expression is a single pure static path (valid for twoway / Repeat) */
    bool      uses_repeat_item;
    bool      uses_repeat_index;
} LnvlBindProg;

typedef struct LnvlBindCompileOpts {
    LnvlBindMode       mode;
    const char        *data_context;      /* NULL or dot-path prefix */
    bool               in_repeat;         /* allows `item` and `index` */
    const char        *repeat_items_path; /* non-NULL when in_repeat (used to build dep path hint) */
    bool               in_component;      /* allows `param.<ident>` */
    const char *const *param_names;
    uint32_t           param_count;
} LnvlBindCompileOpts;

typedef struct LnvlBindError {
    char     code[12];    /* "LNVL4001" .. "LNVL4004" */
    uint32_t rel_offset;  /* byte offset within expr */
    uint32_t rel_length;
    char     message[192];
    char     hint[160];
} LnvlBindError;

/* Validate a canonical model path: ident { "." ident | "[" index "]" }, <= 16 segs, <= 256 bytes (RFC-0015 §2.6). */
bool lnvl_bind_validate_path(const char *path, size_t len);

/* Compile a decoded binding expression string into bounded bytecode.
 * Returns LNV_OK on success, LNV_ERR_PARSE / LNV_ERR_LIMIT_EXCEEDED / LNV_ERR_OUT_OF_MEMORY on failure. */
LnvResult lnvl_bind_compile(const LnvAllocator *alloc, const char *expr, size_t expr_len,
                            const LnvlBindCompileOpts *opts,
                            LnvlBindProg *out_prog, LnvlBindError *out_err);

void lnvl_bind_prog_destroy(const LnvAllocator *alloc, LnvlBindProg *prog);

/* Which component parameters the bytecode reads: bit `slot` (LnvlSemaBcod::param_mask). There are at most 64. The code has
 * passed lnvl_bind_verify_bytecode or comes from the compiler. */
uint64_t lnvl_bind_param_mask(const uint8_t *code, uint32_t code_len);

/* Static bytecode verifier for untrusted .lnvlb BCOD streams (RFC-0015 §4.3).
 * Checks opcode validity, operand bounds, jump targets, exact stack balance (0..64), and OP_RET termination. */
LnvResult lnvl_bind_verify_bytecode(const uint8_t *code, uint32_t code_len,
                                    uint32_t i64_count, uint32_t f64_count,
                                    uint32_t str_count, uint32_t dep_count,
                                    uint32_t param_count, uint16_t *out_max_stack);

/* Locale-independent `fmt` double formatter (RFC-0015 §3.2, PR #112 note):
 * %.14g with CRT 3-digit exponents normalized to 2 digits (e.g., 1e+021 -> 1e+21).
 * Returns false on NaN/Inf or insufficient buffer. */
bool lnvl_bind_format_double(double value, char *out_buf, size_t cap, size_t *out_len);

LNV_EXTERN_C_END

#endif /* LUNIVECT_LAYOUT_BIND_H */
