/*
 * Lunivect Layout Binary - .lnvlb v1 field-by-field LE encoder & untrusted decoder/validator
 * (T3-LAY-02, RFC-0015 §4, specs/lnvlb-format.md).
 * SPDX-License-Identifier: MIT
 *
 * Depends ONLY on Lunivect::Core and src/layout/{syntax,sema}/.
 */
#ifndef LUNIVECT_LAYOUT_BINARY_H
#define LUNIVECT_LAYOUT_BINARY_H

#include "../sema/lnvl_sema.h"

LNV_EXTERN_C_BEGIN

#define LNVLB_FORMAT_VERSION 1u
#define LNVLB_FORMAT_VERSION_WIDE 2u /* a file with colors beyond sRGB (RFC-0055 §4.6), which older readers cannot read; the others
                                      * stay in version 1 */
#define LNVLB_LANG_MAJOR     1u
#define LNVLB_HEADER_SIZE    64u
#define LNVLB_SEC_ENTRY_SIZE 16u
#define LNVLB_MAX_SECTIONS   32u
#define LNVLB_MAX_FILE_BYTES (8u * 1024u * 1024u)

#define LNVLB_FLAG_HAS_DEBUG 0x1u
#define LNVLB_FLAG_HAS_THEME 0x2u

#define LNVLB_SEC_REQUIRED   0x1u

/* Compute Castagnoli CRC32C over arbitrary bytes. */
uint32_t lnvl_crc32c(const void *data, size_t len);

/* Encode a compiled LnvlSemaDoc into a self-contained .lnvlb v1 byte buffer.
 * Caller frees `*out_bytes` via `lnv_free(alloc, *out_bytes, *out_len, 1u)`. */
LnvResult lnvl_binary_encode(const LnvlSemaDoc *doc, bool strip_debug,
                             const LnvAllocator *alloc,
                             uint8_t **out_bytes, size_t *out_len);

/* Decode & strictly validate an untrusted .lnvlb v1 byte buffer into an LnvlSemaDoc.
 * Returns LNV_OK, LNV_ERR_INVALID_DATA, LNV_ERR_UNSUPPORTED, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY. */
LnvResult lnvl_binary_decode(const void *bytes, size_t len,
                             const LnvAllocator *alloc,
                             LnvlSemaDoc **out_doc,
                             char *out_err_buf, size_t err_cap);

struct MachRd_;
/* What reads the section of the state machines: lnvl_binary_machines_. False: not valid, or no memory. */
typedef bool (*LnvlBinaryMachineFn_)(struct MachRd_ *M);
bool lnvl_binary_machines_(struct MachRd_ *M);
/* As lnvl_binary_decode, but `machines_or_null` reads the state machines; NULL: a file that has some is LNV_ERR_PRECONDITION. */
LnvResult lnvl_binary_decode_with_(const void *bytes, size_t len, const LnvAllocator *alloc, LnvlBinaryMachineFn_ machines_or_null,
                                   LnvlSemaDoc **out_doc, char *out_err_buf, size_t err_cap);

LNV_EXTERN_C_END

#endif /* LUNIVECT_LAYOUT_BINARY_H */
