/*
 * Lunivect Platform - early two-phase single-instance guard & local IPC (RFC-0032 §2.2, §3, §4).
 * SPDX-License-Identifier: MIT
 *
 * Self-contained with zero SDL or GPU dependencies so secondary instances can forward arguments
 * and exit within milliseconds before initializing windowing or rendering stacks.
 */
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200809L
#elif defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#  define _DARWIN_C_SOURCE 1
#endif
#include "platform_internal.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__APPLE__)
#  include <TargetConditionals.h>
#endif

#if defined(__ANDROID__) || (defined(__APPLE__) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE && !TARGET_OS_OSX)
#  define LNV_SI_ALWAYS_PRIMARY_ 1
#else
#  define LNV_SI_ALWAYS_PRIMARY_ 0
#endif

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <sddl.h>
#  include <wchar.h>
#elif !LNV_SI_ALWAYS_PRIMARY_
#  if defined(__linux__) && !defined(__ANDROID__)
#    include <dlfcn.h>
#  endif
#  include <errno.h>
#  include <fcntl.h>
#  include <poll.h>
#  include <sys/file.h>
#  include <sys/socket.h>
#  include <sys/stat.h>
#  include <sys/time.h>
#  include <sys/un.h>
#  include <unistd.h>
#endif

#define LNV_SI_MAGIC_            0x3149534Cu /* "LSI1" */
#define LNV_SI_VERSION_          1u
#define LNV_SI_VERSION_2_        2u
#define LNV_SI_HDR_BYTES_        16u
#define LNV_SI_PAYLOAD_HDR_BYTES_ 12u
#define LNV_SI_V2_BATCH_HDR_BYTES_ 16u
#define LNV_SI_V2_PAYLOAD_HDR_BYTES_ (LNV_SI_V2_BATCH_HDR_BYTES_ + LNV_SI_PAYLOAD_HDR_BYTES_)
#define LNV_SI_MAX_BATCHES_      64u
#define LNV_SI_MAX_ASSEMBLIES_   8u
#define LNV_SI_ASSEMBLY_TIMEOUT_MS_ 5000ll
#define LNV_SI_READ_TIMEOUT_MS_  500u
#define LNV_SI_DEFAULT_TIMEOUT_MS_ 2000u
#define LNV_SI_MIN_TIMEOUT_MS_   100u
#define LNV_SI_MAX_TIMEOUT_MS_   10000u
#define LNV_SI_MAX_CONNS_        4

#if !LNV_SI_ALWAYS_PRIMARY_
static const uint8_t LNV_SI_ACK_[4] = {'O', 'K', 0u, 0u};
static LnvAtomicU32 lnv_si_test_destroy_delay_ms_;
static LnvAtomicU32 lnv_si_test_assembly_timeout_ms_;
static LnvAtomicU32 lnv_si_batch_seq_;
#endif

void lnv_si_set_destroy_delay_for_test_(uint32_t delay_ms)
{
#if !LNV_SI_ALWAYS_PRIMARY_
    lnv_atomic_store_u32(&lnv_si_test_destroy_delay_ms_, delay_ms, LNV_ORDER_RELEASE);
#else
    LNV_UNUSED(delay_ms);
#endif
}

void lnv_si_set_assembly_timeout_for_test_(uint32_t timeout_ms)
{
#if !LNV_SI_ALWAYS_PRIMARY_
    lnv_atomic_store_u32(&lnv_si_test_assembly_timeout_ms_, timeout_ms, LNV_ORDER_RELEASE);
#else
    LNV_UNUSED(timeout_ms);
#endif
}

/* ---- Compact FIPS 180-4 SHA-256 (zero external dependencies) --------------------------------- */
static uint32_t lnv_sha_rotr_(uint32_t x, uint32_t n) { return (x >> n) | (x << (32u - n)); }

static void lnv_sha256_block_(uint32_t h[8], const uint8_t block[64])
{
    static const uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };
    uint32_t w[64], a, b, c, d, e, f, g, hh, i;
    for (i = 0u; i < 16u; ++i) {
        w[i] = ((uint32_t)block[i * 4u] << 24u) | ((uint32_t)block[i * 4u + 1u] << 16u) |
               ((uint32_t)block[i * 4u + 2u] << 8u) | (uint32_t)block[i * 4u + 3u];
    }
    for (i = 16u; i < 64u; ++i) {
        uint32_t s0 = lnv_sha_rotr_(w[i - 15u], 7u) ^ lnv_sha_rotr_(w[i - 15u], 18u) ^ (w[i - 15u] >> 3u);
        uint32_t s1 = lnv_sha_rotr_(w[i - 2u], 17u) ^ lnv_sha_rotr_(w[i - 2u], 19u) ^ (w[i - 2u] >> 10u);
        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }
    a = h[0]; b = h[1]; c = h[2]; d = h[3];
    e = h[4]; f = h[5]; g = h[6]; hh = h[7];
    for (i = 0u; i < 64u; ++i) {
        uint32_t S1 = lnv_sha_rotr_(e, 6u) ^ lnv_sha_rotr_(e, 11u) ^ lnv_sha_rotr_(e, 25u);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t temp1 = hh + S1 + ch + k[i] + w[i];
        uint32_t S0 = lnv_sha_rotr_(a, 2u) ^ lnv_sha_rotr_(a, 13u) ^ lnv_sha_rotr_(a, 22u);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t temp2 = S0 + maj;
        hh = g; g = f; f = e; e = d + temp1;
        d = c; c = b; b = a; a = temp1 + temp2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

static void lnv_si_sha256_hex_(const uint8_t *data, size_t len, char out_hex[65])
{
    static const char hex[] = "0123456789abcdef";
    uint32_t h[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };
    uint8_t tail[128];
    size_t off = 0u, rem, pad_len, i;
    uint64_t bit_len = (uint64_t)len * 8ull;

    while (len - off >= 64u) {
        lnv_sha256_block_(h, data + off);
        off += 64u;
    }
    rem = len - off;
    memset(tail, 0, sizeof(tail));
    if (rem > 0u) memcpy(tail, data + off, rem);
    tail[rem] = 0x80u;
    pad_len = (rem < 56u) ? 64u : 128u;
    for (i = 0u; i < 8u; ++i) {
        tail[pad_len - 1u - i] = (uint8_t)(bit_len >> (i * 8u));
    }
    lnv_sha256_block_(h, tail);
    if (pad_len == 128u) lnv_sha256_block_(h, tail + 64u);
    for (i = 0u; i < 8u; ++i) {
        uint32_t v = h[i];
        out_hex[i * 8u + 0u] = hex[(v >> 28u) & 0xFu];
        out_hex[i * 8u + 1u] = hex[(v >> 24u) & 0xFu];
        out_hex[i * 8u + 2u] = hex[(v >> 20u) & 0xFu];
        out_hex[i * 8u + 3u] = hex[(v >> 16u) & 0xFu];
        out_hex[i * 8u + 4u] = hex[(v >> 12u) & 0xFu];
        out_hex[i * 8u + 5u] = hex[(v >> 8u) & 0xFu];
        out_hex[i * 8u + 6u] = hex[(v >> 4u) & 0xFu];
        out_hex[i * 8u + 7u] = hex[v & 0xFu];
    }
    out_hex[64] = '\0';
}

/* ---- Little-endian wire helpers & strict validation ------------------------------------------ */
static uint32_t lnv_si_rd_u32_(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8u) | ((uint32_t)p[2] << 16u) | ((uint32_t)p[3] << 24u);
}

static void lnv_si_wr_u32_(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
    p[2] = (uint8_t)((v >> 16u) & 0xFFu);
    p[3] = (uint8_t)((v >> 24u) & 0xFFu);
}

void lnv_si_msg_free_(const LnvAllocator *a, LnvSiMsg_ *msg)
{
    uint32_t i;
    if (msg == NULL || a == NULL) return;
    if (msg->working_dir != NULL) {
        lnv_free(a, msg->working_dir, msg->cwd_alloc, 1u);
    }
    if (msg->activation_token != NULL) {
        lnv_free(a, msg->activation_token, msg->token_alloc, 1u);
    }
    if (msg->argv != NULL) {
        for (i = 0u; i < msg->argc; ++i) {
            if (msg->argv[i] != NULL && msg->arg_allocs != NULL) {
                lnv_free(a, msg->argv[i], msg->arg_allocs[i], 1u);
            }
        }
        lnv_free(a, msg->argv, msg->argv_alloc, LNV_ALIGNOF(char *));
    }
    if (msg->arg_allocs != NULL) {
        lnv_free(a, msg->arg_allocs, (size_t)msg->argc * sizeof(size_t), LNV_ALIGNOF(size_t));
    }
    memset(msg, 0, sizeof(*msg));
}

static uint64_t lnv_si_rd_u64_(const uint8_t *p)
{
    return (uint64_t)lnv_si_rd_u32_(p) | ((uint64_t)lnv_si_rd_u32_(p + 4u) << 32u);
}

static void lnv_si_wr_u64_(uint8_t *p, uint64_t v)
{
    lnv_si_wr_u32_(p, (uint32_t)(v & 0xFFFFFFFFull));
    lnv_si_wr_u32_(p + 4u, (uint32_t)(v >> 32u));
}

static LnvResult lnv_si_encode_common_(const LnvAllocator *a, uint32_t version, uint32_t sender_pid,
                                       uint64_t batch_id, uint32_t batch_index, uint32_t batch_count,
                                       int argc, const char *const *argv,
                                       const char *working_dir, const char *activation_token,
                                       uint8_t **out_buf, size_t *out_len)
{
    size_t cwd_len = 0u, tok_len = 0u, payload_len = 0u, total_len = 0u;
    size_t arg_lens[LNV_SINGLE_INSTANCE_MAX_ARGC];
    uint8_t *buf;
    size_t off;
    int i;

    if (a == NULL || out_buf == NULL || out_len == NULL) return LNV_ERR_INVALID_ARGUMENT;
    *out_buf = NULL;
    *out_len = 0u;
    if (version != LNV_SI_VERSION_ && version != LNV_SI_VERSION_2_) return LNV_ERR_INVALID_ARGUMENT;
    if (version == LNV_SI_VERSION_2_) {
        if (batch_id == 0ull || batch_count == 0u || batch_count > LNV_SI_MAX_BATCHES_ ||
            batch_index >= batch_count) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
    }
    if (argc < 0 || (uint32_t)argc > LNV_SINGLE_INSTANCE_MAX_ARGC) return LNV_ERR_LIMIT_EXCEEDED;
    if (argc > 0 && argv == NULL) return LNV_ERR_INVALID_ARGUMENT;

    if (working_dir != NULL) {
        cwd_len = strlen(working_dir);
        if (cwd_len > LNV_SINGLE_INSTANCE_MAX_ARG_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    }
    if (activation_token != NULL) {
        tok_len = strlen(activation_token);
        if (tok_len > LNV_SINGLE_INSTANCE_MAX_TOKEN_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    }

    payload_len = (version == LNV_SI_VERSION_2_) ? LNV_SI_V2_PAYLOAD_HDR_BYTES_ : LNV_SI_PAYLOAD_HDR_BYTES_;
    if (lnv_add_overflow_size(payload_len, (size_t)argc * 4u, &payload_len)) return LNV_ERR_LIMIT_EXCEEDED;
    if (lnv_add_overflow_size(payload_len, cwd_len, &payload_len)) return LNV_ERR_LIMIT_EXCEEDED;
    if (lnv_add_overflow_size(payload_len, tok_len, &payload_len)) return LNV_ERR_LIMIT_EXCEEDED;
    for (i = 0; i < argc; ++i) {
        size_t al = argv[i] != NULL ? strlen(argv[i]) : 0u;
        if (al > LNV_SINGLE_INSTANCE_MAX_ARG_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
        arg_lens[i] = al;
        if (lnv_add_overflow_size(payload_len, al, &payload_len)) return LNV_ERR_LIMIT_EXCEEDED;
    }
    if (payload_len > LNV_SINGLE_INSTANCE_MAX_MSG_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    if (lnv_add_overflow_size(LNV_SI_HDR_BYTES_, payload_len, &total_len)) return LNV_ERR_LIMIT_EXCEEDED;

    buf = (uint8_t *)lnv_alloc(a, total_len, 1u);
    if (buf == NULL) return LNV_ERR_OUT_OF_MEMORY;

    lnv_si_wr_u32_(buf + 0u, LNV_SI_MAGIC_);
    lnv_si_wr_u32_(buf + 4u, version);
    lnv_si_wr_u32_(buf + 8u, (uint32_t)payload_len);
    lnv_si_wr_u32_(buf + 12u, sender_pid);

    off = LNV_SI_HDR_BYTES_;
    if (version == LNV_SI_VERSION_2_) {
        lnv_si_wr_u64_(buf + off + 0u, batch_id);
        lnv_si_wr_u32_(buf + off + 8u, batch_index);
        lnv_si_wr_u32_(buf + off + 12u, batch_count);
        off += LNV_SI_V2_BATCH_HDR_BYTES_;
    }
    lnv_si_wr_u32_(buf + off + 0u, (uint32_t)argc);
    lnv_si_wr_u32_(buf + off + 4u, (uint32_t)cwd_len);
    lnv_si_wr_u32_(buf + off + 8u, (uint32_t)tok_len);
    off += LNV_SI_PAYLOAD_HDR_BYTES_;
    for (i = 0; i < argc; ++i) {
        lnv_si_wr_u32_(buf + off, (uint32_t)arg_lens[i]);
        off += 4u;
    }
    if (cwd_len > 0u) {
        memcpy(buf + off, working_dir, cwd_len);
        off += cwd_len;
    }
    if (tok_len > 0u) {
        memcpy(buf + off, activation_token, tok_len);
        off += tok_len;
    }
    for (i = 0; i < argc; ++i) {
        if (arg_lens[i] > 0u) {
            memcpy(buf + off, argv[i], arg_lens[i]);
            off += arg_lens[i];
        }
    }
    *out_buf = buf;
    *out_len = total_len;
    return LNV_OK;
}

LnvResult lnv_si_encode_msg_(const LnvAllocator *a, uint32_t sender_pid,
                             int argc, const char *const *argv,
                             const char *working_dir, const char *activation_token,
                             uint8_t **out_buf, size_t *out_len)
{
    return lnv_si_encode_common_(a, LNV_SI_VERSION_, sender_pid, 0ull, 0u, 1u,
                                 argc, argv, working_dir, activation_token, out_buf, out_len);
}

LnvResult lnv_si_encode_msg_v2_(const LnvAllocator *a, uint32_t sender_pid,
                                uint64_t batch_id, uint32_t batch_index, uint32_t batch_count,
                                int argc, const char *const *argv,
                                const char *working_dir, const char *activation_token,
                                uint8_t **out_buf, size_t *out_len)
{
    return lnv_si_encode_common_(a, LNV_SI_VERSION_2_, sender_pid, batch_id, batch_index, batch_count,
                                 argc, argv, working_dir, activation_token, out_buf, out_len);
}

static LnvResult lnv_si_dup_clean_str_(const LnvAllocator *a, const uint8_t *src, size_t len,
                                       char **out_str, size_t *out_alloc)
{
    char *s;
    if (len == 0u) {
        *out_str = NULL;
        *out_alloc = 0u;
        return LNV_OK;
    }
    if (memchr(src, 0, len) != NULL) return LNV_ERR_INVALID_DATA;
    s = (char *)lnv_alloc(a, len + 1u, 1u);
    if (s == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memcpy(s, src, len);
    s[len] = '\0';
    *out_str = s;
    *out_alloc = len + 1u;
    return LNV_OK;
}

LnvResult lnv_si_decode_msg_(const LnvAllocator *a, const uint8_t *buf, size_t len, LnvSiMsg_ *out_msg)
{
    uint32_t magic, version, payload_len, sender_pid, argc, cwd_len, tok_len, i;
    uint64_t batch_id = 0ull;
    uint32_t batch_index = 0u, batch_count = 1u;
    size_t min_payload, lens_off, off, body_need = 0u, lens_bytes = 0u, total_expected = 0u;
    LnvSiMsg_ msg;
    LnvResult r;

    if (a == NULL || out_msg == NULL) return LNV_ERR_INVALID_ARGUMENT;
    memset(out_msg, 0, sizeof(*out_msg));
    if (buf == NULL || len < LNV_SI_HDR_BYTES_ + LNV_SI_PAYLOAD_HDR_BYTES_) return LNV_ERR_INVALID_DATA;

    magic = lnv_si_rd_u32_(buf + 0u);
    version = lnv_si_rd_u32_(buf + 4u);
    payload_len = lnv_si_rd_u32_(buf + 8u);
    sender_pid = lnv_si_rd_u32_(buf + 12u);
    if (magic != LNV_SI_MAGIC_ || (version != LNV_SI_VERSION_ && version != LNV_SI_VERSION_2_)) {
        return LNV_ERR_INVALID_DATA;
    }
    min_payload = (version == LNV_SI_VERSION_2_) ? LNV_SI_V2_PAYLOAD_HDR_BYTES_ : LNV_SI_PAYLOAD_HDR_BYTES_;
    if (payload_len < min_payload || payload_len > LNV_SINGLE_INSTANCE_MAX_MSG_BYTES) {
        return LNV_ERR_INVALID_DATA;
    }
    if (lnv_add_overflow_size(LNV_SI_HDR_BYTES_, (size_t)payload_len, &total_expected) ||
        len != total_expected) {
        return LNV_ERR_INVALID_DATA;
    }

    off = LNV_SI_HDR_BYTES_;
    if (version == LNV_SI_VERSION_2_) {
        batch_id = lnv_si_rd_u64_(buf + off + 0u);
        batch_index = lnv_si_rd_u32_(buf + off + 8u);
        batch_count = lnv_si_rd_u32_(buf + off + 12u);
        off += LNV_SI_V2_BATCH_HDR_BYTES_;
        if (batch_id == 0ull || batch_count == 0u || batch_count > LNV_SI_MAX_BATCHES_ ||
            batch_index >= batch_count) {
            return LNV_ERR_INVALID_DATA;
        }
    }
    argc = lnv_si_rd_u32_(buf + off + 0u);
    cwd_len = lnv_si_rd_u32_(buf + off + 4u);
    tok_len = lnv_si_rd_u32_(buf + off + 8u);
    off += LNV_SI_PAYLOAD_HDR_BYTES_;
    lens_off = off;

    if (argc > LNV_SINGLE_INSTANCE_MAX_ARGC ||
        cwd_len > LNV_SINGLE_INSTANCE_MAX_ARG_BYTES ||
        tok_len > LNV_SINGLE_INSTANCE_MAX_TOKEN_BYTES) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    if (lnv_mul_overflow_size((size_t)argc, 4u, &lens_bytes) ||
        lnv_add_overflow_size(off, lens_bytes, &body_need) ||
        body_need > len) {
        return LNV_ERR_INVALID_DATA;
    }

    {
        size_t sum = 0u;
        if (lnv_add_overflow_size(body_need, (size_t)cwd_len, &sum) ||
            lnv_add_overflow_size(sum, (size_t)tok_len, &sum) ||
            sum > len) {
            return LNV_ERR_INVALID_DATA;
        }
        for (i = 0u; i < argc; ++i) {
            uint32_t al = lnv_si_rd_u32_(buf + lens_off + (size_t)i * 4u);
            if (al > LNV_SINGLE_INSTANCE_MAX_ARG_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
            if (lnv_add_overflow_size(sum, (size_t)al, &sum) || sum > len) return LNV_ERR_INVALID_DATA;
        }
        if (sum != len) return LNV_ERR_INVALID_DATA;
    }

    memset(&msg, 0, sizeof(msg));
    msg.sender_pid = sender_pid;
    msg.argc = argc;
    msg.batch_id = batch_id;
    msg.batch_index = batch_index;
    msg.batch_count = batch_count;

    off = body_need;
    r = lnv_si_dup_clean_str_(a, buf + off, (size_t)cwd_len, &msg.working_dir, &msg.cwd_alloc);
    if (r != LNV_OK) return r;
    off += (size_t)cwd_len;

    r = lnv_si_dup_clean_str_(a, buf + off, (size_t)tok_len, &msg.activation_token, &msg.token_alloc);
    if (r != LNV_OK) {
        lnv_si_msg_free_(a, &msg);
        return r;
    }
    off += (size_t)tok_len;

    if (argc > 0u) {
        size_t ptr_bytes = 0u, sz_bytes = 0u;
        if (lnv_mul_overflow_size((size_t)argc, sizeof(char *), &ptr_bytes) ||
            lnv_mul_overflow_size((size_t)argc, sizeof(size_t), &sz_bytes)) {
            lnv_si_msg_free_(a, &msg);
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        msg.argv = (char **)lnv_alloc(a, ptr_bytes, LNV_ALIGNOF(char *));
        msg.arg_allocs = (size_t *)lnv_alloc(a, sz_bytes, LNV_ALIGNOF(size_t));
        if (msg.argv == NULL || msg.arg_allocs == NULL) {
            if (msg.argv != NULL) lnv_free(a, msg.argv, ptr_bytes, LNV_ALIGNOF(char *));
            if (msg.arg_allocs != NULL) lnv_free(a, msg.arg_allocs, sz_bytes, LNV_ALIGNOF(size_t));
            msg.argv = NULL;
            msg.arg_allocs = NULL;
            lnv_si_msg_free_(a, &msg);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memset(msg.argv, 0, ptr_bytes);
        memset(msg.arg_allocs, 0, sz_bytes);
        msg.argv_alloc = ptr_bytes;

        for (i = 0u; i < argc; ++i) {
            uint32_t al = lnv_si_rd_u32_(buf + lens_off + (size_t)i * 4u);
            if (al == 0u) {
                char *empty = (char *)lnv_alloc(a, 1u, 1u);
                if (empty == NULL) {
                    lnv_si_msg_free_(a, &msg);
                    return LNV_ERR_OUT_OF_MEMORY;
                }
                empty[0] = '\0';
                msg.argv[i] = empty;
                msg.arg_allocs[i] = 1u;
            } else {
                r = lnv_si_dup_clean_str_(a, buf + off, (size_t)al, &msg.argv[i], &msg.arg_allocs[i]);
                if (r != LNV_OK) {
                    lnv_si_msg_free_(a, &msg);
                    return r;
                }
            }
            off += (size_t)al;
        }
    }

    *out_msg = msg;
    return LNV_OK;
}

LnvResult lnv_si_build_socket_path_for_test_(const char *dir, const char *app_id, uint32_t uid,
                                             size_t sun_path_cap, char *out_path, size_t out_cap)
{
    char key[LNV_SINGLE_INSTANCE_MAX_APP_ID_BYTES + 32u];
    char hex[65];
    size_t dlen, key_len, need;
    int wn;

    if (dir == NULL || app_id == NULL || out_path == NULL || out_cap == 0u) return LNV_ERR_INVALID_ARGUMENT;
    if (!lnv_platform_is_app_id_(app_id, NULL)) return LNV_ERR_INVALID_ARGUMENT;
    dlen = strlen(dir);
    while (dlen > 1u && dir[dlen - 1u] == '/') dlen--;
    /* "s-<16hex>.sock" = 23 bytes + '/' + NUL = 25 bytes overhead. */
    need = dlen + 1u + 23u + 1u;
    if (sun_path_cap == 0u || need > sun_path_cap || need > out_cap) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    wn = snprintf(key, sizeof(key), "%s|%u", app_id, (unsigned)uid);
    if (wn <= 0 || (size_t)wn >= sizeof(key)) return LNV_ERR_INVALID_ARGUMENT;
    key_len = (size_t)wn;
    lnv_si_sha256_hex_((const uint8_t *)key, key_len, hex);
    hex[16] = '\0';
    wn = snprintf(out_path, out_cap, "%.*s/s-%s.sock", (int)dlen, dir, hex);
    if (wn <= 0 || (size_t)wn >= sun_path_cap || (size_t)wn >= out_cap) return LNV_ERR_LIMIT_EXCEEDED;
    return LNV_OK;
}

/* ---- Shared LnvSingleInstance state & bounded inbox ------------------------------------------ */
typedef struct LnvSiAssembly_ {
    bool active;
    uint32_t sender_pid;
    uint64_t batch_id;
    uint32_t batch_count;
    uint32_t received_count;
    int64_t last_ns;
    LnvSiMsg_ *chunks;
    bool *have;
} LnvSiAssembly_;

struct LnvSingleInstance {
    LnvContext *ctx;
    const LnvAllocator *allocator;
    LnvMutex mu;
    bool has_mu;
    LnvCondVar wake_cv;
    bool has_wake_cv;
    uint32_t wake_inflight;
    LnvPlatform *attached_platform;
    LnvSiMsg_ pending[LNV_SINGLE_INSTANCE_MAX_PENDING];
    uint32_t pending_count;
    LnvSiAssembly_ assemblies[LNV_SI_MAX_ASSEMBLIES_];
    LnvAtomicU32 stop;
    LnvThread *listener;
#if defined(_WIN32)
    HANDLE mutex_h;
    HANDLE pipes[LNV_SI_MAX_CONNS_];
    HANDLE stop_ev;
    PSECURITY_DESCRIPTOR user_sd;
    WCHAR pipe_name[128];
#elif !LNV_SI_ALWAYS_PRIMARY_
    int lock_fd;
    int listen_fd;
    int stop_pipe[2];
    char sock_path[128];
    char lock_path[128];
#endif
};

bool lnv_si_get_endpoint_for_test_(const LnvSingleInstance *inst, char *out_buf, size_t out_cap)
{
    if (inst == NULL || out_buf == NULL || out_cap == 0u) return false;
#if defined(_WIN32)
    {
        size_t i = 0u;
        while (inst->pipe_name[i] != L'\0' && i + 1u < out_cap && i < 127u) {
            out_buf[i] = (char)(inst->pipe_name[i] & 0x7Fu);
            i++;
        }
        if (inst->pipe_name[i] != L'\0') return false;
        out_buf[i] = '\0';
        return i > 0u;
    }
#elif !LNV_SI_ALWAYS_PRIMARY_
    {
        size_t sl = strlen(inst->sock_path);
        if (sl == 0u || sl + 1u > out_cap) return false;
        memcpy(out_buf, inst->sock_path, sl + 1u);
        return true;
    }
#else
    out_buf[0] = '\0';
    return false;
#endif
}

static void lnv_si_assembly_free_(const LnvAllocator *a, LnvSiAssembly_ *as)
{
    uint32_t i;
    if (as == NULL || !as->active) return;
    if (as->chunks != NULL) {
        for (i = 0u; i < as->batch_count; ++i) {
            if (as->have != NULL && as->have[i]) lnv_si_msg_free_(a, &as->chunks[i]);
        }
        lnv_free(a, as->chunks, (size_t)as->batch_count * sizeof(LnvSiMsg_), LNV_ALIGNOF(LnvSiMsg_));
    }
    if (as->have != NULL) {
        lnv_free(a, as->have, (size_t)as->batch_count * sizeof(bool), LNV_ALIGNOF(bool));
    }
    memset(as, 0, sizeof(*as));
}

#if !LNV_SI_ALWAYS_PRIMARY_
static void lnv_si_wait_wake_idle_locked_(LnvSingleInstance *inst)
{
    while (inst->wake_inflight > 0u && inst->has_wake_cv) {
        lnv_cond_wait(&inst->wake_cv, &inst->mu);
    }
}

static void lnv_si_enqueue_msg_(LnvSingleInstance *inst, LnvSiMsg_ *msg)
{
    LnvPlatform *wake_target = NULL;
    bool dropped = false;
    lnv_mutex_lock(&inst->mu);
    if (inst->pending_count >= LNV_SINGLE_INSTANCE_MAX_PENDING) {
        dropped = true;
    } else {
        inst->pending[inst->pending_count++] = *msg;
        memset(msg, 0, sizeof(*msg));
        wake_target = inst->attached_platform;
        if (wake_target != NULL) {
            inst->wake_inflight++;
        }
    }
    lnv_mutex_unlock(&inst->mu);
    /* KI-1111: never call lnv_platform_wake (which acquires SDL's event-watch lock) while
     * holding inst->mu, avoiding AB-BA deadlock with EventWatch -> drain_to_platform_. */
    if (wake_target != NULL) {
        lnv_platform_wake(wake_target);
        lnv_mutex_lock(&inst->mu);
        if (inst->wake_inflight > 0u) inst->wake_inflight--;
        if (inst->wake_inflight == 0u && inst->has_wake_cv) {
            lnv_cond_broadcast(&inst->wake_cv);
        }
        lnv_mutex_unlock(&inst->mu);
    }
    if (dropped) {
        lnv_si_msg_free_(inst->allocator, msg);
        lnv_context_log(inst->ctx, LNV_LOG_WARN, "platform", __FILE__, __LINE__,
                        "single-instance inbox full (16); dropped incoming message");
    }
}

static int64_t lnv_si_assembly_timeout_ns_(void)
{
    uint32_t override_ms = lnv_atomic_load_u32(&lnv_si_test_assembly_timeout_ms_, LNV_ORDER_ACQUIRE);
    int64_t ms = (override_ms > 0u) ? (int64_t)override_ms : LNV_SI_ASSEMBLY_TIMEOUT_MS_;
    return ms * LNV_NS_PER_MS;
}

/* Merges all chunks currently held in `slot` into one LnvSiMsg_ and enqueues it; if merging fails
 * (e.g. OOM or overflow), enqueues each received chunk directly so already-ACK'd chunks are never
 * silently dropped (KI-1101). */
static void lnv_si_assembly_flush_(LnvSingleInstance *inst, LnvSiAssembly_ *slot,
                                   bool is_complete, const char *reason)
{
    const LnvAllocator *a = inst->allocator;
    LnvSiMsg_ merged;
    uint32_t i, total_argc = 0u;
    size_t ptr_bytes = 0u, sz_bytes = 0u;
    bool ok = true;

    if (slot == NULL || !slot->active) return;
    if (slot->received_count == 0u) {
        lnv_si_assembly_free_(a, slot);
        return;
    }
    if (!is_complete) {
        lnv_context_log(inst->ctx, LNV_LOG_WARN, "platform", __FILE__, __LINE__,
                        "single-instance: batch %llu incomplete (%u/%u chunks, %s); delivering partial message",
                        (unsigned long long)slot->batch_id, (unsigned)slot->received_count,
                        (unsigned)slot->batch_count, reason != NULL ? reason : "incomplete");
    }

    memset(&merged, 0, sizeof(merged));
    merged.sender_pid = slot->sender_pid;
    merged.batch_id = slot->batch_id;
    merged.batch_count = 1u;

    for (i = 0u; i < slot->batch_count; ++i) {
        if (!slot->have[i]) continue;
        if (total_argc > UINT32_MAX - slot->chunks[i].argc) { ok = false; break; }
        total_argc += slot->chunks[i].argc;
    }
    if (ok && total_argc > 0u) {
        if (lnv_mul_overflow_size((size_t)total_argc, sizeof(char *), &ptr_bytes) ||
            lnv_mul_overflow_size((size_t)total_argc, sizeof(size_t), &sz_bytes)) {
            ok = false;
        } else {
            merged.argv = (char **)lnv_alloc(a, ptr_bytes, LNV_ALIGNOF(char *));
            merged.arg_allocs = (size_t *)lnv_alloc(a, sz_bytes, LNV_ALIGNOF(size_t));
            if (merged.argv == NULL || merged.arg_allocs == NULL) {
                if (merged.argv != NULL) lnv_free(a, merged.argv, ptr_bytes, LNV_ALIGNOF(char *));
                if (merged.arg_allocs != NULL) lnv_free(a, merged.arg_allocs, sz_bytes, LNV_ALIGNOF(size_t));
                merged.argv = NULL;
                merged.arg_allocs = NULL;
                ok = false;
            }
        }
    }

    if (ok) {
        uint32_t dst = 0u;
        merged.argv_alloc = ptr_bytes;
        merged.argc = total_argc;
        for (i = 0u; i < slot->batch_count; ++i) {
            uint32_t j;
            if (!slot->have[i]) continue;
            if (merged.working_dir == NULL && slot->chunks[i].working_dir != NULL) {
                merged.working_dir = slot->chunks[i].working_dir;
                merged.cwd_alloc = slot->chunks[i].cwd_alloc;
                slot->chunks[i].working_dir = NULL;
                slot->chunks[i].cwd_alloc = 0u;
            }
            if (merged.activation_token == NULL && slot->chunks[i].activation_token != NULL) {
                merged.activation_token = slot->chunks[i].activation_token;
                merged.token_alloc = slot->chunks[i].token_alloc;
                slot->chunks[i].activation_token = NULL;
                slot->chunks[i].token_alloc = 0u;
            }
            for (j = 0u; j < slot->chunks[i].argc; ++j) {
                merged.argv[dst] = slot->chunks[i].argv[j];
                merged.arg_allocs[dst] = slot->chunks[i].arg_allocs[j];
                slot->chunks[i].argv[j] = NULL;
                slot->chunks[i].arg_allocs[j] = 0u;
                dst++;
            }
        }
        lnv_si_assembly_free_(a, slot);
        lnv_si_enqueue_msg_(inst, &merged);
        return;
    }

    lnv_context_log(inst->ctx, LNV_LOG_WARN, "platform", __FILE__, __LINE__,
                    "single-instance: batch %llu merge failed; delivering %u received chunk(s) directly",
                    (unsigned long long)slot->batch_id, (unsigned)slot->received_count);
    for (i = 0u; i < slot->batch_count; ++i) {
        if (!slot->have[i]) continue;
        slot->have[i] = false;
        lnv_si_enqueue_msg_(inst, &slot->chunks[i]);
    }
    lnv_si_assembly_free_(a, slot);
}

/* Flushes any incomplete assemblies past their timeout and returns nanoseconds until the next
 * remaining assembly expires (0 if none are active), so listener loops wake on time (KI-1101). */
static int64_t lnv_si_flush_expired_assemblies_(LnvSingleInstance *inst, int64_t now_ns)
{
    const int64_t timeout_ns = lnv_si_assembly_timeout_ns_();
    int64_t min_rem = 0;
    uint32_t i;
    for (i = 0u; i < LNV_SI_MAX_ASSEMBLIES_; ++i) {
        if (!inst->assemblies[i].active) continue;
        {
            int64_t rem = (inst->assemblies[i].last_ns + timeout_ns) - now_ns;
            if (rem <= 0) {
                lnv_si_assembly_flush_(inst, &inst->assemblies[i], false, "timed out");
            } else if (min_rem == 0 || rem < min_rem) {
                min_rem = rem;
            }
        }
    }
    return min_rem;
}

/* Reassembles v2 multi-batch messages keyed by (sender_pid, batch_id) into a single LnvSiMsg_
 * before enqueueing, while v1 and single-batch messages bypass reassembly directly (KI-1101). */
static void lnv_si_ingest_msg_(LnvSingleInstance *inst, LnvSiMsg_ *msg)
{
    const LnvAllocator *a = inst->allocator;
    int64_t now;
    LnvSiAssembly_ *slot = NULL;
    uint32_t i;

    if (msg->batch_count <= 1u || msg->batch_id == 0ull) {
        lnv_si_enqueue_msg_(inst, msg);
        return;
    }
    if (msg->batch_count > LNV_SI_MAX_BATCHES_ || msg->batch_index >= msg->batch_count) {
        lnv_si_msg_free_(a, msg);
        return;
    }

    now = lnv_time_now_ns();
    (void)lnv_si_flush_expired_assemblies_(inst, now);
    for (i = 0u; i < LNV_SI_MAX_ASSEMBLIES_; ++i) {
        if (inst->assemblies[i].active &&
            inst->assemblies[i].sender_pid == msg->sender_pid &&
            inst->assemblies[i].batch_id == msg->batch_id) {
            slot = &inst->assemblies[i];
            break;
        }
    }
    if (slot != NULL) {
        if (slot->batch_count != msg->batch_count || slot->have[msg->batch_index]) {
            lnv_context_log(inst->ctx, LNV_LOG_WARN, "platform", __FILE__, __LINE__,
                            "single-instance: batch %llu duplicate/conflicting chunk %u/%u; delivering directly",
                            (unsigned long long)msg->batch_id, (unsigned)msg->batch_index,
                            (unsigned)msg->batch_count);
            lnv_si_enqueue_msg_(inst, msg);
            return;
        }
    } else {
        uint32_t oldest = 0u;
        for (i = 0u; i < LNV_SI_MAX_ASSEMBLIES_; ++i) {
            if (!inst->assemblies[i].active) { slot = &inst->assemblies[i]; break; }
            if (inst->assemblies[i].last_ns < inst->assemblies[oldest].last_ns) oldest = i;
        }
        if (slot == NULL) {
            slot = &inst->assemblies[oldest];
            lnv_si_assembly_flush_(inst, slot, false, "evicted");
        }
        slot->chunks = (LnvSiMsg_ *)lnv_alloc(a, (size_t)msg->batch_count * sizeof(LnvSiMsg_), LNV_ALIGNOF(LnvSiMsg_));
        slot->have = (bool *)lnv_alloc(a, (size_t)msg->batch_count * sizeof(bool), LNV_ALIGNOF(bool));
        if (slot->chunks == NULL || slot->have == NULL) {
            if (slot->chunks != NULL) lnv_free(a, slot->chunks, (size_t)msg->batch_count * sizeof(LnvSiMsg_), LNV_ALIGNOF(LnvSiMsg_));
            if (slot->have != NULL) lnv_free(a, slot->have, (size_t)msg->batch_count * sizeof(bool), LNV_ALIGNOF(bool));
            memset(slot, 0, sizeof(*slot));
            lnv_context_log(inst->ctx, LNV_LOG_WARN, "platform", __FILE__, __LINE__,
                            "single-instance: out of memory allocating batch %llu slot; delivering chunk directly",
                            (unsigned long long)msg->batch_id);
            lnv_si_enqueue_msg_(inst, msg);
            return;
        }
        memset(slot->chunks, 0, (size_t)msg->batch_count * sizeof(LnvSiMsg_));
        memset(slot->have, 0, (size_t)msg->batch_count * sizeof(bool));
        slot->active = true;
        slot->sender_pid = msg->sender_pid;
        slot->batch_id = msg->batch_id;
        slot->batch_count = msg->batch_count;
        slot->received_count = 0u;
    }

    {
        uint32_t bidx = msg->batch_index;
        slot->chunks[bidx] = *msg;
        memset(msg, 0, sizeof(*msg));
        slot->have[bidx] = true;
        slot->received_count++;
        slot->last_ns = now;
    }

    if (slot->received_count == slot->batch_count) {
        lnv_si_assembly_flush_(inst, slot, true, NULL);
    }
}
#endif

void lnv_si_drain_to_platform_(LnvSingleInstance *inst, LnvPlatform *p)
{
    LnvSiMsg_ batch[LNV_SINGLE_INSTANCE_MAX_PENDING];
    uint32_t count = 0u, i;
    if (inst == NULL || p == NULL || !inst->has_mu) return;
    lnv_mutex_lock(&inst->mu);
    count = inst->pending_count;
    if (count > 0u) {
        memcpy(batch, inst->pending, (size_t)count * sizeof(LnvSiMsg_));
        memset(inst->pending, 0, (size_t)count * sizeof(LnvSiMsg_));
        inst->pending_count = 0u;
    }
    lnv_mutex_unlock(&inst->mu);

    for (i = 0u; i < count; ++i) {
        const char *stack_strs[LNV_SINGLE_INSTANCE_MAX_ARGC + 2u];
        const char **strs = stack_strs;
        size_t dyn_bytes = 0u;
        uint32_t sc = 0u, j;
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_OPEN_FILES;
        ev.window_id = 0u;
        ev.timestamp_ns = lnv_time_now_ns();
        ev.u.open_files.from_second_instance = true;
        if (batch[i].argc > LNV_SINGLE_INSTANCE_MAX_ARGC) {
            size_t total_slots = (size_t)batch[i].argc + 2u;
            if (!lnv_mul_overflow_size(total_slots, sizeof(const char *), &dyn_bytes)) {
                strs = (const char **)lnv_alloc(inst->allocator, dyn_bytes, LNV_ALIGNOF(const char *));
            }
            if (strs == NULL) {
                lnv_si_msg_free_(inst->allocator, &batch[i]);
                continue;
            }
        }
        strs[sc++] = batch[i].working_dir != NULL ? batch[i].working_dir : "";
        strs[sc++] = batch[i].activation_token != NULL ? batch[i].activation_token : "";
        for (j = 0u; j < batch[i].argc; ++j) {
            strs[sc++] = batch[i].argv[j] != NULL ? batch[i].argv[j] : "";
        }
        (void)lnv_platform_queue_event_(p, &ev, strs, sc);
        if (strs != stack_strs) lnv_free(inst->allocator, strs, dyn_bytes, LNV_ALIGNOF(const char *));
        lnv_si_msg_free_(inst->allocator, &batch[i]);
    }
}

void lnv_si_clear_attached_platform_(LnvSingleInstance *inst, LnvPlatform *p)
{
    if (inst == NULL || !inst->has_mu) return;
    lnv_mutex_lock(&inst->mu);
    if (inst->attached_platform == p) {
        inst->attached_platform = NULL;
        if (p != NULL && p->attached_si == inst) p->attached_si = NULL;
    }
#if !LNV_SI_ALWAYS_PRIMARY_
    lnv_si_wait_wake_idle_locked_(inst);
#endif
    lnv_mutex_unlock(&inst->mu);
}

static uint32_t lnv_si_clamp_timeout_ms_(uint32_t ms)
{
    if (ms == 0u) return LNV_SI_DEFAULT_TIMEOUT_MS_;
    if (ms < LNV_SI_MIN_TIMEOUT_MS_) return LNV_SI_MIN_TIMEOUT_MS_;
    if (ms > LNV_SI_MAX_TIMEOUT_MS_) return LNV_SI_MAX_TIMEOUT_MS_;
    return ms;
}

/* ---- Shared multi-batch forwarding helper (RFC-0032 §2.2, §4, KI-1101) ---------------------- */
#if !LNV_SI_ALWAYS_PRIMARY_
typedef LnvResult (*LnvSiSendFn_)(void *user, const uint8_t *wire, size_t wire_len, int64_t deadline_ns);

static LnvResult lnv_si_send_one_batch_(const LnvAllocator *a, uint32_t sender_pid,
                                        bool *io_use_v2, uint64_t batch_id,
                                        uint32_t batch_index, uint32_t total_batches,
                                        uint32_t batch_count, const char *const *batch,
                                        const char *safe_cwd, const char *safe_tok,
                                        int64_t deadline_ns, LnvSiSendFn_ send_fn, void *send_user)
{
    uint8_t *wire = NULL;
    size_t wire_len = 0u;
    LnvResult r;
    if (*io_use_v2) {
        r = lnv_si_encode_msg_v2_(a, sender_pid, batch_id, batch_index, total_batches,
                                  (int)batch_count, batch_count > 0u ? batch : NULL,
                                  safe_cwd, safe_tok, &wire, &wire_len);
    } else {
        r = lnv_si_encode_msg_(a, sender_pid, (int)batch_count, batch_count > 0u ? batch : NULL,
                               safe_cwd, safe_tok, &wire, &wire_len);
    }
    if (r != LNV_OK) return r;
    r = send_fn(send_user, wire, wire_len, deadline_ns);
    lnv_free(a, wire, wire_len, 1u);
    /* Mixed v2-secondary -> old v1-primary compatibility (KI-1101): an older v1 primary closes the
     * connection without ACK on seeing version==2. Retry batch 0 immediately in v1; if accepted,
     * finish all remaining batches in v1 so zero arguments are lost. */
    if (*io_use_v2 && batch_index == 0u && (r == LNV_ERR_NOT_FOUND || r == LNV_ERR_IO)) {
        LnvResult r1 = lnv_si_encode_msg_(a, sender_pid, (int)batch_count, batch_count > 0u ? batch : NULL,
                                          safe_cwd, safe_tok, &wire, &wire_len);
        if (r1 != LNV_OK) return r1;
        r1 = send_fn(send_user, wire, wire_len, deadline_ns);
        lnv_free(a, wire, wire_len, 1u);
        if (r1 == LNV_OK) {
            *io_use_v2 = false;
            return LNV_OK;
        }
        return r1;
    }
    return r;
}

static LnvResult lnv_si_forward_batched_(LnvContext *ctx, const LnvAllocator *a, uint32_t sender_pid,
                                         int argc, const char *const *argv,
                                         const char *working_dir, const char *activation_token,
                                         int64_t deadline_ns, LnvSiSendFn_ send_fn, void *send_user,
                                         bool *out_sent_any)
{
    const char *safe_cwd = working_dir;
    const char *safe_tok = activation_token;
    size_t cwd_len = 0u, tok_len = 0u;
    const char *batch[LNV_SINGLE_INSTANCE_MAX_ARGC];
    uint32_t batch_count = 0u, total_batches = 0u, batch_index = 0u;
    size_t base_payload, batch_payload = 0u;
    bool sent_any = false, use_v2 = false;
    uint64_t batch_id = 0ull;
    int i;
    if (out_sent_any != NULL) *out_sent_any = false;

    if (safe_cwd != NULL) {
        cwd_len = strlen(safe_cwd);
        if (cwd_len > LNV_SINGLE_INSTANCE_MAX_ARG_BYTES) {
            lnv_context_log(ctx, LNV_LOG_WARN, "platform", __FILE__, __LINE__,
                            "single-instance: working_dir exceeds %u bytes; omitting",
                            (unsigned)LNV_SINGLE_INSTANCE_MAX_ARG_BYTES);
            safe_cwd = NULL;
            cwd_len = 0u;
        }
    }
    if (safe_tok != NULL) {
        tok_len = strlen(safe_tok);
        if (tok_len > LNV_SINGLE_INSTANCE_MAX_TOKEN_BYTES) {
            lnv_context_log(ctx, LNV_LOG_WARN, "platform", __FILE__, __LINE__,
                            "single-instance: activation_token exceeds %u bytes; omitting",
                            (unsigned)LNV_SINGLE_INSTANCE_MAX_TOKEN_BYTES);
            safe_tok = NULL;
            tok_len = 0u;
        }
    }
    /* Plan total batch count using the v2 header budget so both v2 and v1 fallback split identically. */
    base_payload = LNV_SI_V2_PAYLOAD_HDR_BYTES_ + cwd_len + tok_len;
    batch_payload = base_payload;
    batch_count = 0u;
    for (i = (argc >= 1) ? 1 : 0; i < argc; ++i) {
        const char *arg = (argv != NULL && argv[i] != NULL) ? argv[i] : "";
        size_t al = strlen(arg);
        size_t add_bytes;
        if (al > LNV_SINGLE_INSTANCE_MAX_ARG_BYTES) {
            lnv_context_log(ctx, LNV_LOG_WARN, "platform", __FILE__, __LINE__,
                            "single-instance: skipping argv[%d] (%zu bytes > %u limit)",
                            i, al, (unsigned)LNV_SINGLE_INSTANCE_MAX_ARG_BYTES);
            continue;
        }
        add_bytes = 4u + al;
        if (batch_count > 0u &&
            (batch_count >= LNV_SINGLE_INSTANCE_MAX_ARGC ||
             batch_payload + add_bytes > LNV_SINGLE_INSTANCE_MAX_MSG_BYTES)) {
            total_batches++;
            batch_count = 0u;
            batch_payload = base_payload;
        }
        batch_count++;
        batch_payload += add_bytes;
    }
    if (batch_count > 0u || total_batches == 0u) total_batches++;

    /* Single-batch launches (common case) and extreme >64-batch launches use v1 directly for zero
     * overhead and direct compatibility with older primaries; 2..64 batches use v2 atomic merging. */
    use_v2 = (total_batches >= 2u && total_batches <= LNV_SI_MAX_BATCHES_);
    if (use_v2) {
        uint32_t seq = lnv_atomic_fetch_add_u32(&lnv_si_batch_seq_, 1u, LNV_ORDER_RELAXED) + 1u;
        batch_id = ((uint64_t)lnv_time_now_ns() << 16u) ^ ((uint64_t)sender_pid << 32u) ^ (uint64_t)seq;
        if (batch_id == 0ull) batch_id = 1ull;
    }

    batch_count = 0u;
    batch_payload = base_payload;
    /* Skip argv[0] (program path): OPEN_FILES from a second instance carries CLI args after argv[0]. */
    for (i = (argc >= 1) ? 1 : 0; i < argc; ++i) {
        const char *arg = (argv != NULL && argv[i] != NULL) ? argv[i] : "";
        size_t al = strlen(arg);
        size_t add_bytes;
        if (al > LNV_SINGLE_INSTANCE_MAX_ARG_BYTES) continue;
        add_bytes = 4u + al;
        if (batch_count > 0u &&
            (batch_count >= LNV_SINGLE_INSTANCE_MAX_ARGC ||
             batch_payload + add_bytes > LNV_SINGLE_INSTANCE_MAX_MSG_BYTES)) {
            LnvResult r = lnv_si_send_one_batch_(a, sender_pid, &use_v2, batch_id,
                                                 batch_index, total_batches,
                                                 batch_count, batch, safe_cwd, safe_tok,
                                                 deadline_ns, send_fn, send_user);
            if (r != LNV_OK) return r;
            sent_any = true;
            if (out_sent_any != NULL) *out_sent_any = true;
            batch_index++;
            batch_count = 0u;
            batch_payload = base_payload;
        }
        batch[batch_count++] = arg;
        batch_payload += add_bytes;
    }

    if (batch_count > 0u || !sent_any) {
        LnvResult r = lnv_si_send_one_batch_(a, sender_pid, &use_v2, batch_id,
                                             batch_index, total_batches,
                                             batch_count, batch, safe_cwd, safe_tok,
                                             deadline_ns, send_fn, send_user);
        if (r != LNV_OK) return r;
    }
    return LNV_OK;
}
#endif

LnvResult lnv_si_forward_batched_for_test_(LnvContext *ctx, const LnvAllocator *a, uint32_t sender_pid,
                                           int argc, const char *const *argv,
                                           const char *working_dir, const char *activation_token,
                                           int64_t deadline_ns, LnvSiTestSendFn_ send_fn, void *send_user,
                                           bool *out_sent_any)
{
#if !LNV_SI_ALWAYS_PRIMARY_
    return lnv_si_forward_batched_(ctx, a, sender_pid, argc, argv, working_dir, activation_token,
                                   deadline_ns, send_fn, send_user, out_sent_any);
#else
    LNV_UNUSED(ctx); LNV_UNUSED(a); LNV_UNUSED(sender_pid); LNV_UNUSED(argc); LNV_UNUSED(argv);
    LNV_UNUSED(working_dir); LNV_UNUSED(activation_token); LNV_UNUSED(deadline_ns);
    LNV_UNUSED(send_fn); LNV_UNUSED(send_user); LNV_UNUSED(out_sent_any);
    return LNV_ERR_UNSUPPORTED;
#endif
}

/* ---- Platform-specific lock & IPC backends --------------------------------------------------- */
#if defined(_WIN32)

static bool lnv_si_win32_get_token_sid_(HANDLE tok, TOKEN_USER **out_tu, PSID *out_sid)
{
    DWORD need = 0u;
    TOKEN_USER *tu = NULL;
    *out_tu = NULL;
    *out_sid = NULL;
    (void)GetTokenInformation(tok, TokenUser, NULL, 0u, &need);
    if (need == 0u || need > 65536u) return false;
    tu = (TOKEN_USER *)HeapAlloc(GetProcessHeap(), 0u, need);
    if (tu == NULL) return false;
    if (!GetTokenInformation(tok, TokenUser, tu, need, &need)) {
        HeapFree(GetProcessHeap(), 0u, tu);
        return false;
    }
    *out_tu = tu;
    *out_sid = tu->User.Sid;
    return true;
}

static bool lnv_si_win32_user_sa_(SECURITY_ATTRIBUTES *out_sa, PSECURITY_DESCRIPTOR *out_sd,
                                  char out_sid_utf8[256])
{
    HANDLE tok = NULL;
    TOKEN_USER *tu = NULL;
    PSID sid = NULL;
    LPWSTR sid_w = NULL;
    BOOL ok = FALSE;

    memset(out_sa, 0, sizeof(*out_sa));
    *out_sd = NULL;
    out_sid_utf8[0] = '\0';

    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
    if (lnv_si_win32_get_token_sid_(tok, &tu, &sid) &&
        ConvertSidToStringSidW(sid, &sid_w) && sid_w != NULL) {
        int n = WideCharToMultiByte(CP_UTF8, 0, sid_w, -1, out_sid_utf8, 256, NULL, NULL);
        if (n > 1) {
            size_t sid_wlen = wcslen(sid_w);
            size_t sddl_cap = sid_wlen + 32u;
            WCHAR *sddl = (WCHAR *)HeapAlloc(GetProcessHeap(), 0u, sddl_cap * sizeof(WCHAR));
            if (sddl != NULL) {
                swprintf(sddl, sddl_cap, L"D:(A;;GA;;;%ls)", sid_w);
                ok = ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, out_sd, NULL);
                HeapFree(GetProcessHeap(), 0u, sddl);
            }
        }
    }
    if (sid_w != NULL) LocalFree(sid_w);
    if (tu != NULL) HeapFree(GetProcessHeap(), 0u, tu);
    CloseHandle(tok);
    if (!ok || *out_sd == NULL) {
        if (*out_sd != NULL) { LocalFree(*out_sd); *out_sd = NULL; }
        return false;
    }
    out_sa->nLength = (DWORD)sizeof(*out_sa);
    out_sa->lpSecurityDescriptor = *out_sd;
    out_sa->bInheritHandle = FALSE;
    return true;
}

static bool lnv_si_win32_verify_server_sid_(HANDLE pipe, ULONG *out_srv_pid)
{
    ULONG srv_pid = 0u;
    HANDLE my_tok = NULL, srv_proc = NULL, srv_tok = NULL;
    TOKEN_USER *my_tu = NULL, *srv_tu = NULL;
    PSID my_sid = NULL, srv_sid = NULL;
    bool match = false;

    *out_srv_pid = 0u;
    if (!GetNamedPipeServerProcessId(pipe, &srv_pid) || srv_pid == 0u) return false;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &my_tok)) return false;
    if (!lnv_si_win32_get_token_sid_(my_tok, &my_tu, &my_sid)) goto done;
    srv_proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)srv_pid);
    if (srv_proc == NULL) goto done;
    if (!OpenProcessToken(srv_proc, TOKEN_QUERY, &srv_tok)) goto done;
    if (!lnv_si_win32_get_token_sid_(srv_tok, &srv_tu, &srv_sid)) goto done;
    if (EqualSid(my_sid, srv_sid)) {
        match = true;
        *out_srv_pid = srv_pid;
    }
done:
    if (srv_tu != NULL) HeapFree(GetProcessHeap(), 0u, srv_tu);
    if (srv_tok != NULL) CloseHandle(srv_tok);
    if (srv_proc != NULL) CloseHandle(srv_proc);
    if (my_tu != NULL) HeapFree(GetProcessHeap(), 0u, my_tu);
    if (my_tok != NULL) CloseHandle(my_tok);
    return match;
}

static void lnv_si_win32_cancel_and_wait_(HANDLE pipe, OVERLAPPED *ov)
{
    DWORD dummy = 0u;
    (void)CancelIo(pipe);
    (void)GetOverlappedResult(pipe, ov, &dummy, TRUE);
}

static HANDLE lnv_si_win32_create_pipe_(const WCHAR *pipe_name, SECURITY_ATTRIBUTES *sa, bool first_instance)
{
    DWORD open_mode = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED;
    if (first_instance) open_mode |= FILE_FLAG_FIRST_PIPE_INSTANCE;
    return CreateNamedPipeW(pipe_name, open_mode,
                            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                            LNV_SI_MAX_CONNS_,
                            (DWORD)(LNV_SINGLE_INSTANCE_MAX_MSG_BYTES + LNV_SI_HDR_BYTES_),
                            (DWORD)(LNV_SINGLE_INSTANCE_MAX_MSG_BYTES + LNV_SI_HDR_BYTES_),
                            0u, sa);
}

typedef enum LnvSiSlotState_ {
    LNV_SI_SLOT_FREE_ = 0,
    LNV_SI_SLOT_CONNECTING_,
    LNV_SI_SLOT_READ_HDR_,
    LNV_SI_SLOT_READ_BODY_,
    LNV_SI_SLOT_WRITE_ACK_,
    LNV_SI_SLOT_WAIT_EOF_
} LnvSiSlotState_;

typedef struct LnvSiWinSlot_ {
    HANDLE pipe;
    HANDLE ev;
    OVERLAPPED ov;
    bool io_pending;
    LnvSiSlotState_ state;
    int64_t deadline_ns;
    uint8_t hdr[LNV_SI_HDR_BYTES_];
    uint8_t *full;
    size_t total;
    size_t done;
    uint8_t eof_byte;
} LnvSiWinSlot_;

static void lnv_si_win32_slot_free_buf_(const LnvAllocator *a, LnvSiWinSlot_ *s)
{
    if (s->full != NULL) {
        lnv_free(a, s->full, s->total, 1u);
        s->full = NULL;
        s->total = 0u;
    }
}

static void lnv_si_win32_slot_close_(const LnvAllocator *a, LnvSiWinSlot_ *s)
{
    if (s->io_pending && s->pipe != INVALID_HANDLE_VALUE) {
        lnv_si_win32_cancel_and_wait_(s->pipe, &s->ov);
        s->io_pending = false;
    }
    lnv_si_win32_slot_free_buf_(a, s);
    if (s->pipe != INVALID_HANDLE_VALUE) {
        if (s->state >= LNV_SI_SLOT_READ_HDR_) (void)DisconnectNamedPipe(s->pipe);
        CloseHandle(s->pipe);
        s->pipe = INVALID_HANDLE_VALUE;
    }
    s->state = LNV_SI_SLOT_FREE_;
    s->done = 0u;
}

static void lnv_si_win32_slot_step_(LnvSingleInstance *inst, LnvSiWinSlot_ *s, SECURITY_ATTRIBUTES *sa);

static void lnv_si_win32_slot_arm_(LnvSingleInstance *inst, LnvSiWinSlot_ *s, SECURITY_ATTRIBUTES *sa)
{
    if (s->io_pending && s->pipe != INVALID_HANDLE_VALUE) {
        lnv_si_win32_cancel_and_wait_(s->pipe, &s->ov);
        s->io_pending = false;
    }
    lnv_si_win32_slot_free_buf_(inst->allocator, s);
    s->done = 0u;
    if (s->pipe != INVALID_HANDLE_VALUE && s->state >= LNV_SI_SLOT_READ_HDR_) {
        (void)DisconnectNamedPipe(s->pipe);
    }
    if (s->pipe == INVALID_HANDLE_VALUE) {
        s->pipe = lnv_si_win32_create_pipe_(inst->pipe_name, sa, false);
        if (s->pipe == INVALID_HANDLE_VALUE) {
            s->state = LNV_SI_SLOT_FREE_;
            return;
        }
    }
    memset(&s->ov, 0, sizeof(s->ov));
    s->ov.hEvent = s->ev;
    ResetEvent(s->ev);
    if (ConnectNamedPipe(s->pipe, &s->ov)) {
        s->state = LNV_SI_SLOT_READ_HDR_;
        s->deadline_ns = lnv_time_now_ns() + (int64_t)LNV_SI_READ_TIMEOUT_MS_ * LNV_NS_PER_MS;
        lnv_si_win32_slot_step_(inst, s, sa);
        return;
    }
    {
        DWORD err = GetLastError();
        if (err == ERROR_PIPE_CONNECTED) {
            s->state = LNV_SI_SLOT_READ_HDR_;
            s->deadline_ns = lnv_time_now_ns() + (int64_t)LNV_SI_READ_TIMEOUT_MS_ * LNV_NS_PER_MS;
            lnv_si_win32_slot_step_(inst, s, sa);
        } else if (err == ERROR_IO_PENDING) {
            s->state = LNV_SI_SLOT_CONNECTING_;
            s->io_pending = true;
        } else {
            CloseHandle(s->pipe);
            s->pipe = INVALID_HANDLE_VALUE;
            s->state = LNV_SI_SLOT_FREE_;
        }
    }
}

static void lnv_si_win32_slot_step_(LnvSingleInstance *inst, LnvSiWinSlot_ *s, SECURITY_ATTRIBUTES *sa)
{
    while (!s->io_pending && s->pipe != INVALID_HANDLE_VALUE &&
           lnv_atomic_load_u32(&inst->stop, LNV_ORDER_ACQUIRE) == 0u) {
        DWORD xfer = 0u;
        BOOL ok;
        if (s->state == LNV_SI_SLOT_READ_HDR_) {
            if (s->done >= LNV_SI_HDR_BYTES_) {
                uint32_t ver = lnv_si_rd_u32_(s->hdr + 4u);
                uint32_t payload_len;
                size_t total = 0u;
                if (lnv_si_rd_u32_(s->hdr + 0u) != LNV_SI_MAGIC_ ||
                    (ver != LNV_SI_VERSION_ && ver != LNV_SI_VERSION_2_)) {
                    lnv_si_win32_slot_arm_(inst, s, sa);
                    return;
                }
                payload_len = lnv_si_rd_u32_(s->hdr + 8u);
                if (payload_len < (ver == LNV_SI_VERSION_2_ ? LNV_SI_V2_PAYLOAD_HDR_BYTES_ : LNV_SI_PAYLOAD_HDR_BYTES_) ||
                    payload_len > LNV_SINGLE_INSTANCE_MAX_MSG_BYTES ||
                    lnv_add_overflow_size(LNV_SI_HDR_BYTES_, (size_t)payload_len, &total)) {
                    lnv_si_win32_slot_arm_(inst, s, sa);
                    return;
                }
                s->full = (uint8_t *)lnv_alloc(inst->allocator, total, 1u);
                if (s->full == NULL) {
                    lnv_si_win32_slot_arm_(inst, s, sa);
                    return;
                }
                memcpy(s->full, s->hdr, LNV_SI_HDR_BYTES_);
                s->total = total;
                s->done = LNV_SI_HDR_BYTES_;
                s->state = LNV_SI_SLOT_READ_BODY_;
                continue;
            }
            memset(&s->ov, 0, sizeof(s->ov));
            s->ov.hEvent = s->ev;
            ResetEvent(s->ev);
            ok = ReadFile(s->pipe, s->hdr + s->done, (DWORD)(LNV_SI_HDR_BYTES_ - s->done), &xfer, &s->ov);
            if (ok) {
                if (xfer == 0u) { lnv_si_win32_slot_arm_(inst, s, sa); return; }
                s->done += (size_t)xfer;
                continue;
            }
            if (GetLastError() == ERROR_IO_PENDING) { s->io_pending = true; return; }
            lnv_si_win32_slot_arm_(inst, s, sa);
            return;
        }
        if (s->state == LNV_SI_SLOT_READ_BODY_) {
            if (s->done >= s->total) {
                LnvSiMsg_ msg;
                LnvResult dr;
                memset(&msg, 0, sizeof(msg));
                dr = lnv_si_decode_msg_(inst->allocator, s->full, s->total, &msg);
                lnv_si_win32_slot_free_buf_(inst->allocator, s);
                if (dr != LNV_OK) {
                    lnv_si_win32_slot_arm_(inst, s, sa);
                    return;
                }
                lnv_si_ingest_msg_(inst, &msg);
                s->done = 0u;
                s->state = LNV_SI_SLOT_WRITE_ACK_;
                s->deadline_ns = lnv_time_now_ns() + (int64_t)LNV_SI_READ_TIMEOUT_MS_ * LNV_NS_PER_MS;
                continue;
            }
            memset(&s->ov, 0, sizeof(s->ov));
            s->ov.hEvent = s->ev;
            ResetEvent(s->ev);
            ok = ReadFile(s->pipe, s->full + s->done, (DWORD)(s->total - s->done), &xfer, &s->ov);
            if (ok) {
                if (xfer == 0u) { lnv_si_win32_slot_arm_(inst, s, sa); return; }
                s->done += (size_t)xfer;
                continue;
            }
            if (GetLastError() == ERROR_IO_PENDING) { s->io_pending = true; return; }
            lnv_si_win32_slot_arm_(inst, s, sa);
            return;
        }
        if (s->state == LNV_SI_SLOT_WRITE_ACK_) {
            if (s->done >= sizeof(LNV_SI_ACK_)) {
                s->state = LNV_SI_SLOT_WAIT_EOF_;
                s->deadline_ns = lnv_time_now_ns() + (int64_t)LNV_SI_READ_TIMEOUT_MS_ * LNV_NS_PER_MS;
                continue;
            }
            memset(&s->ov, 0, sizeof(s->ov));
            s->ov.hEvent = s->ev;
            ResetEvent(s->ev);
            ok = WriteFile(s->pipe, LNV_SI_ACK_ + s->done, (DWORD)(sizeof(LNV_SI_ACK_) - s->done), &xfer, &s->ov);
            if (ok) {
                if (xfer == 0u) { lnv_si_win32_slot_arm_(inst, s, sa); return; }
                s->done += (size_t)xfer;
                continue;
            }
            if (GetLastError() == ERROR_IO_PENDING) { s->io_pending = true; return; }
            lnv_si_win32_slot_arm_(inst, s, sa);
            return;
        }
        if (s->state == LNV_SI_SLOT_WAIT_EOF_) {
            /* Wait up to LNV_SI_READ_TIMEOUT_MS_ for peer EOF (stop_ev cancels immediately) so
             * the client reads ACK before DisconnectNamedPipe without blocking destroy. */
            memset(&s->ov, 0, sizeof(s->ov));
            s->ov.hEvent = s->ev;
            ResetEvent(s->ev);
            ok = ReadFile(s->pipe, &s->eof_byte, 1u, &xfer, &s->ov);
            if (!ok && GetLastError() == ERROR_IO_PENDING) { s->io_pending = true; return; }
            lnv_si_win32_slot_arm_(inst, s, sa);
            return;
        }
        return;
    }
}

static void lnv_si_win32_thread_(void *arg)
{
    LnvSingleInstance *inst = (LnvSingleInstance *)arg;
    LnvSiWinSlot_ slots[LNV_SI_MAX_CONNS_];
    SECURITY_ATTRIBUTES sa;
    int i;

    memset(slots, 0, sizeof(slots));
    for (i = 0; i < LNV_SI_MAX_CONNS_; ++i) {
        slots[i].pipe = inst->pipes[i];
        inst->pipes[i] = INVALID_HANDLE_VALUE;
        slots[i].ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    }
    if (inst->user_sd == NULL) {
        for (i = 0; i < LNV_SI_MAX_CONNS_; ++i) {
            lnv_si_win32_slot_close_(inst->allocator, &slots[i]);
            if (slots[i].ev != NULL) CloseHandle(slots[i].ev);
        }
        return;
    }
    sa.nLength = (DWORD)sizeof(sa);
    sa.lpSecurityDescriptor = inst->user_sd;
    sa.bInheritHandle = FALSE;

    for (i = 0; i < LNV_SI_MAX_CONNS_; ++i) {
        if (slots[i].ev != NULL) lnv_si_win32_slot_arm_(inst, &slots[i], &sa);
    }

    while (lnv_atomic_load_u32(&inst->stop, LNV_ORDER_ACQUIRE) == 0u) {
        HANDLE waits[1 + LNV_SI_MAX_CONNS_];
        DWORD nwaits = 1u;
        DWORD wait_ms = INFINITE;
        int64_t now = lnv_time_now_ns();

        waits[0] = inst->stop_ev;
        {
            int64_t asm_rem_ns = lnv_si_flush_expired_assemblies_(inst, now);
            if (asm_rem_ns > 0) {
                DWORD rem_ms = (DWORD)(asm_rem_ns / 1000000ll + 1ll);
                if (wait_ms == INFINITE || rem_ms < wait_ms) wait_ms = rem_ms;
            }
        }
        for (i = 0; i < LNV_SI_MAX_CONNS_; ++i) {
            if (slots[i].ev == NULL) continue;
            if (slots[i].state == LNV_SI_SLOT_FREE_) {
                lnv_si_win32_slot_arm_(inst, &slots[i], &sa);
                if (slots[i].state == LNV_SI_SLOT_FREE_ && (wait_ms == INFINITE || wait_ms > 10u)) {
                    wait_ms = 10u;
                }
            }
            if (slots[i].state >= LNV_SI_SLOT_READ_HDR_) {
                int64_t rem_ns = slots[i].deadline_ns - now;
                if (rem_ns <= 0) {
                    lnv_si_win32_slot_arm_(inst, &slots[i], &sa);
                    continue;
                }
                {
                    DWORD rem_ms = (DWORD)(rem_ns / 1000000ll + 1ll);
                    if (wait_ms == INFINITE || rem_ms < wait_ms) wait_ms = rem_ms;
                }
            }
            if (slots[i].io_pending) waits[nwaits++] = slots[i].ev;
        }

        (void)WaitForMultipleObjects(nwaits, waits, FALSE, wait_ms);
        if (lnv_atomic_load_u32(&inst->stop, LNV_ORDER_ACQUIRE) != 0u) break;

        now = lnv_time_now_ns();
        for (i = 0; i < LNV_SI_MAX_CONNS_; ++i) {
            if (!slots[i].io_pending) continue;
            if (WaitForSingleObject(slots[i].ev, 0u) == WAIT_OBJECT_0) {
                DWORD xfer = 0u;
                BOOL ok = GetOverlappedResult(slots[i].pipe, &slots[i].ov, &xfer, FALSE);
                slots[i].io_pending = false;
                if (slots[i].state == LNV_SI_SLOT_CONNECTING_) {
                    if (ok) {
                        slots[i].state = LNV_SI_SLOT_READ_HDR_;
                        slots[i].done = 0u;
                        slots[i].deadline_ns = now + (int64_t)LNV_SI_READ_TIMEOUT_MS_ * LNV_NS_PER_MS;
                        lnv_si_win32_slot_step_(inst, &slots[i], &sa);
                    } else {
                        lnv_si_win32_slot_arm_(inst, &slots[i], &sa);
                    }
                } else if (slots[i].state == LNV_SI_SLOT_WAIT_EOF_) {
                    lnv_si_win32_slot_arm_(inst, &slots[i], &sa);
                } else if (ok && xfer > 0u) {
                    slots[i].done += (size_t)xfer;
                    lnv_si_win32_slot_step_(inst, &slots[i], &sa);
                } else {
                    lnv_si_win32_slot_arm_(inst, &slots[i], &sa);
                }
            } else if (slots[i].state >= LNV_SI_SLOT_READ_HDR_ && now >= slots[i].deadline_ns) {
                lnv_si_win32_slot_arm_(inst, &slots[i], &sa);
            }
        }
        (void)lnv_si_flush_expired_assemblies_(inst, lnv_time_now_ns());
    }

    for (i = 0; i < LNV_SI_MAX_CONNS_; ++i) {
        lnv_si_win32_slot_close_(inst->allocator, &slots[i]);
        if (slots[i].ev != NULL) CloseHandle(slots[i].ev);
    }
}

static void lnv_si_retry_sleep_(int64_t deadline_ns)
{
    int64_t rem_ns = deadline_ns - lnv_time_now_ns();
    if (rem_ns <= 0) return;
    if (rem_ns > 10 * LNV_NS_PER_MS) rem_ns = 10 * LNV_NS_PER_MS;
    lnv_sleep_ns(rem_ns);
}

static LnvResult lnv_si_win32_forward_(void *user, const uint8_t *wire, size_t wire_len, int64_t deadline_ns)
{
    const WCHAR *pipe_name = (const WCHAR *)user;
    HANDLE pipe = INVALID_HANDLE_VALUE;
    ULONG srv_pid = 0u;
    size_t sent = 0u, got = 0u;
    uint8_t ack[4];

    for (;;) {
        int64_t rem_ns;
        DWORD err;
        pipe = CreateFileW(pipe_name, GENERIC_READ | GENERIC_WRITE, 0u, NULL, OPEN_EXISTING,
                           SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, NULL);
        if (pipe != INVALID_HANDLE_VALUE) break;
        err = GetLastError();
        if (err == ERROR_ACCESS_DENIED) return LNV_ERR_ACCESS_DENIED;
        rem_ns = deadline_ns - lnv_time_now_ns();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_BROKEN_PIPE ||
            err == ERROR_NO_DATA || err == ERROR_PIPE_NOT_CONNECTED) {
            lnv_si_retry_sleep_(deadline_ns);
            return LNV_ERR_NOT_FOUND;
        }
        if (rem_ns <= 0) return LNV_ERR_TIMEOUT;
        if (err == ERROR_PIPE_BUSY) {
            int64_t wait_ms = rem_ns / 1000000ll + 1ll;
            if (wait_ms > 50ll) wait_ms = 50ll;
            if (!WaitNamedPipeW(pipe_name, (DWORD)wait_ms) && GetLastError() == ERROR_FILE_NOT_FOUND) {
                lnv_si_retry_sleep_(deadline_ns);
                return LNV_ERR_NOT_FOUND;
            }
        } else {
            return LNV_ERR_TIMEOUT;
        }
    }
    if (!lnv_si_win32_verify_server_sid_(pipe, &srv_pid)) {
        CloseHandle(pipe);
        return LNV_ERR_ACCESS_DENIED;
    }
    (void)AllowSetForegroundWindow((DWORD)srv_pid);
    while (sent < wire_len) {
        DWORD wr = 0u;
        if (!WriteFile(pipe, wire + sent, (DWORD)(wire_len - sent), &wr, NULL) || wr == 0u) {
            DWORD werr = GetLastError();
            CloseHandle(pipe);
            if (werr == ERROR_BROKEN_PIPE || werr == ERROR_NO_DATA ||
                werr == ERROR_PIPE_NOT_CONNECTED || werr == ERROR_INVALID_HANDLE) {
                lnv_si_retry_sleep_(deadline_ns);
                return LNV_ERR_NOT_FOUND;
            }
            return LNV_ERR_TIMEOUT;
        }
        sent += (size_t)wr;
    }
    while (got < sizeof(ack)) {
        DWORD avail = 0u, rd = 0u;
        if (!PeekNamedPipe(pipe, NULL, 0u, NULL, &avail, NULL)) {
            DWORD perr = GetLastError();
            CloseHandle(pipe);
            if (perr == ERROR_BROKEN_PIPE || perr == ERROR_NO_DATA ||
                perr == ERROR_PIPE_NOT_CONNECTED || perr == ERROR_INVALID_HANDLE) {
                lnv_si_retry_sleep_(deadline_ns);
                return LNV_ERR_NOT_FOUND;
            }
            return LNV_ERR_TIMEOUT;
        }
        if (avail == 0u) {
            if (lnv_time_now_ns() >= deadline_ns) {
                CloseHandle(pipe);
                return LNV_ERR_TIMEOUT;
            }
            lnv_sleep_ns(2 * LNV_NS_PER_MS);
            continue;
        }
        if (!ReadFile(pipe, ack + got, (DWORD)(sizeof(ack) - got), &rd, NULL) || rd == 0u) {
            DWORD rerr = GetLastError();
            CloseHandle(pipe);
            if (rerr == ERROR_BROKEN_PIPE || rerr == ERROR_NO_DATA ||
                rerr == ERROR_PIPE_NOT_CONNECTED || rerr == ERROR_INVALID_HANDLE) {
                lnv_si_retry_sleep_(deadline_ns);
                return LNV_ERR_NOT_FOUND;
            }
            return LNV_ERR_TIMEOUT;
        }
        got += (size_t)rd;
    }
    CloseHandle(pipe);
    return memcmp(ack, LNV_SI_ACK_, sizeof(ack)) == 0 ? LNV_OK : LNV_ERR_IO;
}

#elif !LNV_SI_ALWAYS_PRIMARY_

#if defined(MSG_NOSIGNAL)
#  define LNV_SI_SEND_FLAGS_ MSG_NOSIGNAL
#else
#  define LNV_SI_SEND_FLAGS_ 0
#endif

static void lnv_si_posix_no_sigpipe_(int fd)
{
#if defined(SO_NOSIGPIPE)
    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, (socklen_t)sizeof(one));
#else
    LNV_UNUSED(fd);
#endif
}

#if !defined(__APPLE__)
static bool lnv_si_posix_is_safe_xdg_(const char *p)
{
    size_t i;
    if (p == NULL || p[0] != '/') return false;
    for (i = 0u; p[i] != '\0'; ++i) {
        unsigned char c = (unsigned char)p[i];
        if (c < 0x20u || c == 0x7fu) return false;
        if (p[i] == '.' && p[i + 1u] == '.' &&
            (i == 0u || p[i - 1u] == '/') &&
            (p[i + 2u] == '\0' || p[i + 2u] == '/')) {
            return false;
        }
    }
    return true;
}
#endif

static bool lnv_si_posix_ensure_dir_(const char *path, int *out_dir_fd)
{
    struct stat st;
    uid_t uid = geteuid();
    int open_flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW;
    int dfd;
    *out_dir_fd = -1;
#if defined(O_CLOEXEC)
    open_flags |= O_CLOEXEC;
#endif
    if (mkdir(path, 0700) != 0 && errno != EEXIST) return false;
    /* Open with O_DIRECTORY|O_NOFOLLOW and inspect/fix mode via fstat/fchmod to avoid TOCTOU. */
    dfd = open(path, open_flags);
    if (dfd < 0) return false;
#if !defined(O_CLOEXEC)
    (void)fcntl(dfd, F_SETFD, FD_CLOEXEC);
#endif
    if (fstat(dfd, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != uid) {
        close(dfd);
        return false;
    }
    if ((st.st_mode & 0077) != 0 && fchmod(dfd, 0700) != 0) {
        close(dfd);
        return false;
    }
    *out_dir_fd = dfd;
    return true;
}

static LnvResult lnv_si_posix_paths_(const char *app_id, char out_sock[128], char out_lock[128], int *out_dir_fd)
{
    uid_t uid = geteuid();
    char dir[96];
    /* Threat model: XDG_RUNTIME_DIR is session-scoped; validated via lnv_si_posix_is_safe_xdg_ and opened with O_DIRECTORY|O_NOFOLLOW + fstat uid check + fchmod(0700). */
    const char *xdg = getenv("XDG_RUNTIME_DIR");
    bool ok_dir = false;
    size_t sun_cap = sizeof(((struct sockaddr_un *)0)->sun_path);
    *out_dir_fd = -1;

#if !defined(__APPLE__)
    if (lnv_si_posix_is_safe_xdg_(xdg)) {
        int n = snprintf(dir, sizeof(dir), "%s/lunivect", xdg);
        if (n > 0 && (size_t)n < sizeof(dir) &&
            lnv_si_build_socket_path_for_test_(dir, app_id, (uint32_t)uid, sun_cap, out_sock, 128u) == LNV_OK &&
            lnv_si_posix_ensure_dir_(dir, out_dir_fd)) {
            ok_dir = true;
        }
    }
#endif
    LNV_UNUSED(xdg);
    if (!ok_dir) {
        int n = snprintf(dir, sizeof(dir), "/tmp/lnv-%u", (unsigned)uid);
        if (n <= 0 || (size_t)n >= sizeof(dir)) return LNV_ERR_LIMIT_EXCEEDED;
        if (lnv_si_build_socket_path_for_test_(dir, app_id, (uint32_t)uid, sun_cap, out_sock, 128u) != LNV_OK) {
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        if (!lnv_si_posix_ensure_dir_(dir, out_dir_fd)) return LNV_ERR_IO;
    }
    {
        size_t sl = strlen(out_sock);
        if (sl + 1u > 128u || sl < 5u) {
            if (*out_dir_fd >= 0) { close(*out_dir_fd); *out_dir_fd = -1; }
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        memcpy(out_lock, out_sock, sl - 4u);
        memcpy(out_lock + (sl - 4u), "lock", 5u);
    }
    return LNV_OK;
}

typedef enum LnvSiPosixState_ {
    LNV_SI_PX_FREE_ = 0,
    LNV_SI_PX_READ_HDR_,
    LNV_SI_PX_READ_BODY_,
    LNV_SI_PX_WRITE_ACK_
} LnvSiPosixState_;

typedef struct LnvSiPosixSlot_ {
    int fd;
    LnvSiPosixState_ state;
    int64_t deadline_ns;
    uint8_t hdr[LNV_SI_HDR_BYTES_];
    uint8_t *full;
    size_t total;
    size_t done;
} LnvSiPosixSlot_;

static void lnv_si_posix_slot_close_(const LnvAllocator *a, LnvSiPosixSlot_ *s)
{
    if (s->full != NULL) {
        lnv_free(a, s->full, s->total, 1u);
        s->full = NULL;
        s->total = 0u;
    }
    if (s->fd >= 0) {
        close(s->fd);
        s->fd = -1;
    }
    s->state = LNV_SI_PX_FREE_;
    s->done = 0u;
}

static void lnv_si_posix_slot_io_(LnvSingleInstance *inst, LnvSiPosixSlot_ *s)
{
    while (s->fd >= 0 && lnv_atomic_load_u32(&inst->stop, LNV_ORDER_ACQUIRE) == 0u) {
        if (s->state == LNV_SI_PX_READ_HDR_) {
            ssize_t r = recv(s->fd, s->hdr + s->done, LNV_SI_HDR_BYTES_ - s->done, 0);
            if (r < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) return;
                lnv_si_posix_slot_close_(inst->allocator, s);
                return;
            }
            if (r == 0) { lnv_si_posix_slot_close_(inst->allocator, s); return; }
            s->done += (size_t)r;
            if (s->done < LNV_SI_HDR_BYTES_) continue;
            {
                uint32_t ver = lnv_si_rd_u32_(s->hdr + 4u);
                uint32_t payload_len;
                size_t total = 0u;
                if (lnv_si_rd_u32_(s->hdr + 0u) != LNV_SI_MAGIC_ ||
                    (ver != LNV_SI_VERSION_ && ver != LNV_SI_VERSION_2_)) {
                    lnv_si_posix_slot_close_(inst->allocator, s);
                    return;
                }
                payload_len = lnv_si_rd_u32_(s->hdr + 8u);
                if (payload_len < (ver == LNV_SI_VERSION_2_ ? LNV_SI_V2_PAYLOAD_HDR_BYTES_ : LNV_SI_PAYLOAD_HDR_BYTES_) ||
                    payload_len > LNV_SINGLE_INSTANCE_MAX_MSG_BYTES ||
                    lnv_add_overflow_size(LNV_SI_HDR_BYTES_, (size_t)payload_len, &total)) {
                    lnv_si_posix_slot_close_(inst->allocator, s);
                    return;
                }
                s->full = (uint8_t *)lnv_alloc(inst->allocator, total, 1u);
                if (s->full == NULL) {
                    lnv_si_posix_slot_close_(inst->allocator, s);
                    return;
                }
                memcpy(s->full, s->hdr, LNV_SI_HDR_BYTES_);
                s->total = total;
                s->done = LNV_SI_HDR_BYTES_;
                s->state = LNV_SI_PX_READ_BODY_;
            }
        } else if (s->state == LNV_SI_PX_READ_BODY_) {
            ssize_t r = recv(s->fd, s->full + s->done, s->total - s->done, 0);
            if (r < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) return;
                lnv_si_posix_slot_close_(inst->allocator, s);
                return;
            }
            if (r == 0) { lnv_si_posix_slot_close_(inst->allocator, s); return; }
            s->done += (size_t)r;
            if (s->done < s->total) continue;
            {
                LnvSiMsg_ msg;
                LnvResult dr;
                memset(&msg, 0, sizeof(msg));
                dr = lnv_si_decode_msg_(inst->allocator, s->full, s->total, &msg);
                lnv_free(inst->allocator, s->full, s->total, 1u);
                s->full = NULL;
                s->total = 0u;
                if (dr != LNV_OK) {
                    lnv_si_posix_slot_close_(inst->allocator, s);
                    return;
                }
                lnv_si_ingest_msg_(inst, &msg);
                s->done = 0u;
                s->state = LNV_SI_PX_WRITE_ACK_;
            }
        } else if (s->state == LNV_SI_PX_WRITE_ACK_) {
            ssize_t w = send(s->fd, LNV_SI_ACK_ + s->done, sizeof(LNV_SI_ACK_) - s->done, LNV_SI_SEND_FLAGS_);
            if (w < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) return;
                lnv_si_posix_slot_close_(inst->allocator, s);
                return;
            }
            if (w == 0) { lnv_si_posix_slot_close_(inst->allocator, s); return; }
            s->done += (size_t)w;
            if (s->done >= sizeof(LNV_SI_ACK_)) {
                lnv_si_posix_slot_close_(inst->allocator, s);
                return;
            }
        } else {
            return;
        }
    }
}

static void lnv_si_posix_thread_(void *arg)
{
    LnvSingleInstance *inst = (LnvSingleInstance *)arg;
    LnvSiPosixSlot_ slots[LNV_SI_MAX_CONNS_];
    int i;

    memset(slots, 0, sizeof(slots));
    for (i = 0; i < LNV_SI_MAX_CONNS_; ++i) slots[i].fd = -1;

    while (lnv_atomic_load_u32(&inst->stop, LNV_ORDER_ACQUIRE) == 0u) {
        struct pollfd fds[2 + LNV_SI_MAX_CONNS_];
        int slot_idx[LNV_SI_MAX_CONNS_];
        nfds_t nfd = 0u;
        int active = 0;
        int wait_ms = -1;
        int64_t now = lnv_time_now_ns();
        int prc;
        nfds_t listen_pos = (nfds_t)-1;
        nfds_t first_slot_pos;

        for (i = 0; i < LNV_SI_MAX_CONNS_; ++i) {
            if (slots[i].fd < 0) continue;
            if (now >= slots[i].deadline_ns) {
                lnv_si_posix_slot_close_(inst->allocator, &slots[i]);
                continue;
            }
            active++;
        }
        {
            int64_t asm_rem_ns = lnv_si_flush_expired_assemblies_(inst, now);
            if (asm_rem_ns > 0) {
                int rem_ms = (int)(asm_rem_ns / 1000000ll + 1ll);
                if (wait_ms < 0 || rem_ms < wait_ms) wait_ms = rem_ms;
            }
        }

        fds[nfd].fd = inst->stop_pipe[0];
        fds[nfd].events = POLLIN;
        fds[nfd].revents = 0;
        nfd++;

        if (active < LNV_SI_MAX_CONNS_ && inst->listen_fd >= 0) {
            listen_pos = nfd;
            fds[nfd].fd = inst->listen_fd;
            fds[nfd].events = POLLIN;
            fds[nfd].revents = 0;
            nfd++;
        }

        first_slot_pos = nfd;
        for (i = 0; i < LNV_SI_MAX_CONNS_; ++i) {
            if (slots[i].fd < 0) continue;
            {
                int64_t rem_ns = slots[i].deadline_ns - now;
                int rem_ms = rem_ns <= 0 ? 1 : (int)(rem_ns / 1000000ll + 1ll);
                if (wait_ms < 0 || rem_ms < wait_ms) wait_ms = rem_ms;
            }
            slot_idx[nfd - first_slot_pos] = i;
            fds[nfd].fd = slots[i].fd;
            fds[nfd].events = (slots[i].state == LNV_SI_PX_WRITE_ACK_) ? POLLOUT : POLLIN;
            fds[nfd].revents = 0;
            nfd++;
        }

        prc = poll(fds, nfd, wait_ms);
        if (lnv_atomic_load_u32(&inst->stop, LNV_ORDER_ACQUIRE) != 0u) break;
        if (prc < 0) continue;
        if ((fds[0].revents & (POLLIN | POLLHUP | POLLERR)) != 0) break;

        now = lnv_time_now_ns();
        for (i = 0; i < (int)(nfd - first_slot_pos); ++i) {
            LnvSiPosixSlot_ *s = &slots[slot_idx[i]];
            if (s->fd < 0) continue;
            if (fds[first_slot_pos + (nfds_t)i].revents != 0) {
                lnv_si_posix_slot_io_(inst, s);
            } else if (now >= s->deadline_ns) {
                lnv_si_posix_slot_close_(inst->allocator, s);
            }
        }

        if (listen_pos != (nfds_t)-1 && (fds[listen_pos].revents & POLLIN) != 0) {
            for (;;) {
                int free_i = -1;
                int cfd, fl;
                for (i = 0; i < LNV_SI_MAX_CONNS_; ++i) {
                    if (slots[i].fd < 0) { free_i = i; break; }
                }
                if (free_i < 0) break;
                cfd = accept(inst->listen_fd, NULL, NULL);
                if (cfd < 0) break;
                (void)fcntl(cfd, F_SETFD, FD_CLOEXEC);
                fl = fcntl(cfd, F_GETFL, 0);
                if (fl >= 0) (void)fcntl(cfd, F_SETFL, fl | O_NONBLOCK);
                lnv_si_posix_no_sigpipe_(cfd);
                slots[free_i].fd = cfd;
                slots[free_i].state = LNV_SI_PX_READ_HDR_;
                slots[free_i].deadline_ns = lnv_time_now_ns() + (int64_t)LNV_SI_READ_TIMEOUT_MS_ * LNV_NS_PER_MS;
                slots[free_i].done = 0u;
                lnv_si_posix_slot_io_(inst, &slots[free_i]);
            }
        }
        (void)lnv_si_flush_expired_assemblies_(inst, lnv_time_now_ns());
    }

    for (i = 0; i < LNV_SI_MAX_CONNS_; ++i) {
        lnv_si_posix_slot_close_(inst->allocator, &slots[i]);
    }
    /* Close the listening socket before returning so peers queued in the backlog see immediate
     * teardown instead of stalling until destroy finishes (KI-2200). */
    if (inst->listen_fd >= 0) {
        close(inst->listen_fd);
        inst->listen_fd = -1;
    }
}

static void lnv_si_posix_retry_sleep_(int64_t deadline_ns)
{
    int64_t rem_ns = deadline_ns - lnv_time_now_ns();
    if (rem_ns <= 0) return;
    if (rem_ns > 10 * LNV_NS_PER_MS) rem_ns = 10 * LNV_NS_PER_MS;
    lnv_sleep_ns(rem_ns);
}

static LnvResult lnv_si_posix_forward_(void *user, const uint8_t *wire, size_t wire_len, int64_t deadline_ns)
{
    const char *sock_path = (const char *)user;
    struct sockaddr_un addr;
    size_t sl = strlen(sock_path);
    int fd = -1;
    size_t sent = 0u, got = 0u;
    uint8_t ack[4];

    if (sl >= sizeof(addr.sun_path)) return LNV_ERR_LIMIT_EXCEEDED;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, sock_path, sl + 1u);

    for (;;) {
        int con_err;
        int fl;
        fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) return LNV_ERR_IO;
        (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
        fl = fcntl(fd, F_GETFL, 0);
        if (fl >= 0) (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
        lnv_si_posix_no_sigpipe_(fd);
        if (connect(fd, (const struct sockaddr *)&addr, (socklen_t)sizeof(addr)) == 0) break;
        con_err = errno;
        close(fd);
        fd = -1;
        /* Always return LNV_ERR_NOT_FOUND on transient/teardown errors so acquire() re-tries
         * flock() rather than looping inside connect() until timeout (KI-2200). */
        if (con_err == ENOENT || con_err == ECONNREFUSED || con_err == EAGAIN || con_err == EWOULDBLOCK ||
            con_err == EINPROGRESS || con_err == ECONNRESET || con_err == ECONNABORTED || con_err == EPIPE) {
            lnv_si_posix_retry_sleep_(deadline_ns);
            return LNV_ERR_NOT_FOUND;
        }
        if (lnv_time_now_ns() >= deadline_ns) return LNV_ERR_TIMEOUT;
        lnv_si_posix_retry_sleep_(deadline_ns);
    }
    while (sent < wire_len) {
        int64_t rem_ns = deadline_ns - lnv_time_now_ns();
        struct pollfd pfd;
        int prc;
        ssize_t n;
        if (rem_ns <= 0) { close(fd); return LNV_ERR_TIMEOUT; }
        pfd.fd = fd; pfd.events = POLLOUT; pfd.revents = 0;
        prc = poll(&pfd, 1u, (int)(rem_ns / 1000000ll + 1ll));
        if (prc < 0 && errno == EINTR) continue;
        if (prc <= 0) { close(fd); return LNV_ERR_TIMEOUT; }
        n = send(fd, wire + sent, wire_len - sent, LNV_SI_SEND_FLAGS_);
        if (n <= 0) {
            int serr = errno;
            if (n < 0 && (serr == EAGAIN || serr == EWOULDBLOCK || serr == EINTR)) {
                continue;
            }
            close(fd);
            if (n == 0 || serr == EPIPE || serr == ECONNRESET || serr == ECONNABORTED || serr == ENOTCONN) {
                lnv_si_posix_retry_sleep_(deadline_ns);
                return LNV_ERR_NOT_FOUND;
            }
            return LNV_ERR_TIMEOUT;
        }
        sent += (size_t)n;
    }
    while (got < sizeof(ack)) {
        int64_t rem_ns = deadline_ns - lnv_time_now_ns();
        struct pollfd pfd;
        int prc;
        ssize_t n;
        if (rem_ns <= 0) { close(fd); return LNV_ERR_TIMEOUT; }
        pfd.fd = fd; pfd.events = POLLIN; pfd.revents = 0;
        prc = poll(&pfd, 1u, (int)(rem_ns / 1000000ll + 1ll));
        if (prc < 0 && errno == EINTR) continue;
        if (prc <= 0) { close(fd); return LNV_ERR_TIMEOUT; }
        n = recv(fd, ack + got, sizeof(ack) - got, 0);
        if (n <= 0) {
            int rerr = errno;
            if (n < 0 && (rerr == EAGAIN || rerr == EWOULDBLOCK || rerr == EINTR)) {
                continue;
            }
            close(fd);
            /* On macOS/XNU closing listen_fd aborts queued peers with ECONNABORTED/ENOTCONN (KI-2200). */
            if (n == 0 || rerr == ECONNRESET || rerr == ECONNABORTED || rerr == ENOTCONN || rerr == EPIPE) {
                lnv_si_posix_retry_sleep_(deadline_ns);
                return LNV_ERR_NOT_FOUND;
            }
            return LNV_ERR_TIMEOUT;
        }
        got += (size_t)n;
    }
    close(fd);
    return memcmp(ack, LNV_SI_ACK_, sizeof(ack)) == 0 ? LNV_OK : LNV_ERR_IO;
}

#if defined(__linux__) && !defined(__ANDROID__)
/* Minimal self-contained xdg_activation_v1 token requester (zero SDL/Wayland link deps; KI-1096). */
typedef struct LnvSiWlMsg_ {
    const char *name;
    const char *signature;
    const void **types;
} LnvSiWlMsg_;

typedef struct LnvSiWlIface_ {
    const char *name;
    int version;
    int method_count;
    const LnvSiWlMsg_ *methods;
    int event_count;
    const LnvSiWlMsg_ *events;
} LnvSiWlIface_;

static const void *lnv_si_wl_null_types_[2] = {NULL, NULL};
static const LnvSiWlMsg_ lnv_si_wl_tok_reqs_[] = {
    {"set_serial", "uo", lnv_si_wl_null_types_},
    {"set_app_id", "s", lnv_si_wl_null_types_},
    {"set_surface", "o", lnv_si_wl_null_types_},
    {"commit", "", lnv_si_wl_null_types_},
    {"destroy", "", lnv_si_wl_null_types_},
};
static const LnvSiWlMsg_ lnv_si_wl_tok_evs_[] = {
    {"done", "s", lnv_si_wl_null_types_},
};
static const LnvSiWlIface_ lnv_si_wl_tok_iface_ = {
    "xdg_activation_token_v1", 1, 5, lnv_si_wl_tok_reqs_, 1, lnv_si_wl_tok_evs_
};
static const void *lnv_si_wl_get_tok_types_[1] = {&lnv_si_wl_tok_iface_};

static const LnvSiWlMsg_ lnv_si_wl_act_reqs_[] = {
    {"destroy", "", lnv_si_wl_null_types_},
    {"get_activation_token", "n", lnv_si_wl_get_tok_types_},
    {"activate", "so", lnv_si_wl_null_types_},
};
static const LnvSiWlIface_ lnv_si_wl_act_iface_ = {
    "xdg_activation_v1", 1, 3, lnv_si_wl_act_reqs_, 0, NULL
};

typedef struct LnvSiWlReqCtx_ {
    void *(*marshal_ctor_ver)(void *proxy, uint32_t op, const void *iface, uint32_t ver, ...);
    void (*marshal)(void *proxy, uint32_t op, ...);
    void (*destroy_proxy)(void *proxy);
    int (*add_listener)(void *proxy, void (**impl)(void), void *data);
    void *activation;
    char *out_tok;
    size_t out_cap;
    bool got_tok;
} LnvSiWlReqCtx_;

static void lnv_si_wl_reg_global_(void *data, void *reg, uint32_t name, const char *iface, uint32_t ver)
{
    LnvSiWlReqCtx_ *c = (LnvSiWlReqCtx_ *)data;
    LNV_UNUSED(ver);
    if (c->activation == NULL && iface != NULL && strcmp(iface, "xdg_activation_v1") == 0) {
        c->activation = c->marshal_ctor_ver(reg, 0u /* bind */, &lnv_si_wl_act_iface_, 1u,
                                            name, "xdg_activation_v1", 1u, NULL);
    }
}
static void lnv_si_wl_reg_remove_(void *data, void *reg, uint32_t name)
{ LNV_UNUSED(data); LNV_UNUSED(reg); LNV_UNUSED(name); }

typedef struct LnvSiWlRegL_ {
    void (*global)(void *, void *, uint32_t, const char *, uint32_t);
    void (*remove)(void *, void *, uint32_t);
} LnvSiWlRegL_;
static const LnvSiWlRegL_ lnv_si_wl_reg_l_ = { lnv_si_wl_reg_global_, lnv_si_wl_reg_remove_ };

static void lnv_si_wl_tok_done_(void *data, void *tok, const char *str)
{
    LnvSiWlReqCtx_ *c = (LnvSiWlReqCtx_ *)data;
    LNV_UNUSED(tok);
    if (str == NULL || str[0] == '\0' || c->out_tok == NULL || c->out_cap == 0u) return;
    {
        size_t n = strlen(str);
        if (n >= c->out_cap) n = c->out_cap - 1u;
        memcpy(c->out_tok, str, n);
        c->out_tok[n] = '\0';
        c->got_tok = true;
    }
}
typedef struct LnvSiWlTokL_ {
    void (*done)(void *, void *, const char *);
} LnvSiWlTokL_;
static const LnvSiWlTokL_ lnv_si_wl_tok_l_ = { lnv_si_wl_tok_done_ };

static bool lnv_si_wl_sym_(void *lib, const char *name, void *out)
{
    void *s = dlsym(lib, name);
    if (s == NULL) return false;
    memcpy(out, &s, sizeof(s));
    return true;
}

static void lnv_si_wl_request_token_(const char *app_id, char *out_tok, size_t out_cap)
{
    void *lib;
    void *(*dpy_connect)(const char *);
    void (*dpy_disconnect)(void *);
    int (*dpy_roundtrip)(void *);
    const void *reg_iface;
    LnvSiWlReqCtx_ c;
    void *dpy = NULL, *reg = NULL, *tok = NULL;
    void (**impl)(void) = NULL;
    const void *rl = &lnv_si_wl_reg_l_;
    const void *tl = &lnv_si_wl_tok_l_;

    if (out_tok == NULL || out_cap == 0u) return;
    out_tok[0] = '\0';
    if (getenv("WAYLAND_DISPLAY") == NULL || getenv("WAYLAND_DISPLAY")[0] == '\0') return;

    lib = dlopen("libwayland-client.so.0", RTLD_LAZY | RTLD_LOCAL);
    if (lib == NULL) return;
    memset(&c, 0, sizeof(c));
    c.out_tok = out_tok;
    c.out_cap = out_cap;
    if (!lnv_si_wl_sym_(lib, "wl_display_connect", &dpy_connect) ||
        !lnv_si_wl_sym_(lib, "wl_display_disconnect", &dpy_disconnect) ||
        !lnv_si_wl_sym_(lib, "wl_display_roundtrip", &dpy_roundtrip) ||
        !lnv_si_wl_sym_(lib, "wl_proxy_marshal_constructor_versioned", &c.marshal_ctor_ver) ||
        !lnv_si_wl_sym_(lib, "wl_proxy_marshal", &c.marshal) ||
        !lnv_si_wl_sym_(lib, "wl_proxy_destroy", &c.destroy_proxy) ||
        !lnv_si_wl_sym_(lib, "wl_proxy_add_listener", &c.add_listener)) {
        return;
    }
    reg_iface = dlsym(lib, "wl_registry_interface");
    if (reg_iface == NULL) return;

    dpy = dpy_connect(NULL);
    if (dpy == NULL) return;
    reg = c.marshal_ctor_ver(dpy, 1u /* get_registry */, reg_iface, 1u, NULL);
    if (reg != NULL) {
        memcpy(&impl, &rl, sizeof(impl));
        (void)c.add_listener(reg, impl, &c);
        (void)dpy_roundtrip(dpy);
        if (c.activation != NULL) {
            tok = c.marshal_ctor_ver(c.activation, 1u /* get_activation_token */,
                                     &lnv_si_wl_tok_iface_, 1u, NULL);
            if (tok != NULL) {
                memcpy(&impl, &tl, sizeof(impl));
                (void)c.add_listener(tok, impl, &c);
                if (app_id != NULL && app_id[0] != '\0') {
                    c.marshal(tok, 1u /* set_app_id */, app_id);
                }
                c.marshal(tok, 3u /* commit */);
                (void)dpy_roundtrip(dpy);
                c.marshal(tok, 4u /* destroy */);
                c.destroy_proxy(tok);
            }
            c.marshal(c.activation, 0u /* destroy */);
            c.destroy_proxy(c.activation);
        }
        c.destroy_proxy(reg);
    }
    dpy_disconnect(dpy);
}
#endif

static void lnv_si_consume_launch_token_(const char *app_id, char *out_tok, size_t out_cap)
{
    const char *env;
    out_tok[0] = '\0';
    env = getenv("XDG_ACTIVATION_TOKEN");
    if (env != NULL && env[0] != '\0') {
        size_t n = strlen(env);
        if (n >= out_cap) n = out_cap - 1u;
        memcpy(out_tok, env, n);
        out_tok[n] = '\0';
        (void)unsetenv("XDG_ACTIVATION_TOKEN");
        return;
    }
    env = getenv("DESKTOP_STARTUP_ID");
    if (env != NULL && env[0] != '\0') {
        size_t n = strlen(env);
        if (n >= out_cap) n = out_cap - 1u;
        memcpy(out_tok, env, n);
        out_tok[n] = '\0';
        (void)unsetenv("DESKTOP_STARTUP_ID");
        return;
    }
#if defined(__linux__) && !defined(__ANDROID__)
    lnv_si_wl_request_token_(app_id, out_tok, out_cap);
#else
    LNV_UNUSED(app_id);
#endif
}

#endif

/* ---- Public API ------------------------------------------------------------------------------ */
LnvResult lnv_single_instance_acquire(LnvContext *ctx,
                                      const LnvSingleInstanceDesc *desc,
                                      LnvSingleInstance **out_handle,
                                      bool *out_is_primary)
{
    static const char fn[] = "lnv_single_instance_acquire";
    const LnvAllocator *a;
    size_t app_len = 0u;
    int argc = 0;
    const char *const *argv = NULL;
    const char *working_dir = NULL;
    uint32_t timeout_ms = LNV_SI_DEFAULT_TIMEOUT_MS_;
    LnvSingleInstance *inst = NULL;

    LNV_VERIFY_ARG(out_handle != NULL && out_is_primary != NULL);
    *out_handle = NULL;
    *out_is_primary = false;
    LNV_VERIFY_ARG(ctx != NULL && desc != NULL);
    if (lnv_context_check_thread(ctx) != LNV_OK) {
        return lnv_context_fail(ctx, LNV_ERR_WRONG_THREAD, "%s: not context owner thread", fn);
    }
    if (!LNV_DESC_HAS(desc, LnvSingleInstanceDesc, app_id) ||
        !lnv_platform_is_app_id_(desc->app_id, &app_len)) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                "%s: app_id must be 1..128 ASCII [A-Za-z0-9._-]", fn);
    }
    if (LNV_DESC_HAS(desc, LnvSingleInstanceDesc, argc)) argc = desc->argc;
    if (LNV_DESC_HAS(desc, LnvSingleInstanceDesc, argv)) argv = desc->argv;
    if (LNV_DESC_HAS(desc, LnvSingleInstanceDesc, working_dir)) working_dir = desc->working_dir;
    if (LNV_DESC_HAS(desc, LnvSingleInstanceDesc, forward_timeout_ms)) {
        timeout_ms = lnv_si_clamp_timeout_ms_(desc->forward_timeout_ms);
    }
    if (argc < 0) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: argc must be >= 0", fn);
    }
    if (argc > 0 && argv == NULL) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: argv is NULL with argc > 0", fn);
    }
    a = lnv_context_allocator(ctx);

#if LNV_SI_ALWAYS_PRIMARY_
    LNV_UNUSED(argc); LNV_UNUSED(argv); LNV_UNUSED(working_dir);
    LNV_UNUSED(timeout_ms); LNV_UNUSED(app_len);
    inst = (LnvSingleInstance *)lnv_alloc(a, sizeof(*inst), LNV_ALIGNOF(LnvSingleInstance));
    if (inst == NULL) return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    memset(inst, 0, sizeof(*inst));
    inst->ctx = ctx;
    inst->allocator = a;
    if (lnv_mutex_init(&inst->mu) != LNV_OK) {
        lnv_free(a, inst, sizeof(*inst), LNV_ALIGNOF(LnvSingleInstance));
        return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: mutex init failed", fn);
    }
    inst->has_mu = true;
    *out_handle = inst;
    *out_is_primary = true;
    return LNV_OK;

#elif defined(_WIN32)
    {
        SECURITY_ATTRIBUTES sa;
        PSECURITY_DESCRIPTOR sd = NULL;
        char sid_utf8[256];
        char key[LNV_SINGLE_INSTANCE_MAX_APP_ID_BYTES + 296u];
        char hex[65];
        WCHAR hex_w[33];
        WCHAR mutex_name[128];
        WCHAR pipe_name[128];
        DWORD session_id = 0u;
        HANDLE mh;
        int kn;
        size_t hi;

        if (!lnv_si_win32_user_sa_(&sa, &sd, sid_utf8)) {
            return lnv_context_fail(ctx, LNV_ERR_IO, "%s: failed to resolve current user SID/DACL", fn);
        }
        if (!ProcessIdToSessionId(GetCurrentProcessId(), &session_id)) {
            LocalFree(sd);
            return lnv_context_fail(ctx, LNV_ERR_IO, "%s: ProcessIdToSessionId failed (%lu)", fn,
                                    (unsigned long)GetLastError());
        }
        kn = snprintf(key, sizeof(key), "%s|%s|%lu", desc->app_id, sid_utf8, (unsigned long)session_id);
        if (kn <= 0 || (size_t)kn >= sizeof(key)) {
            LocalFree(sd);
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: key overflow", fn);
        }
        lnv_si_sha256_hex_((const uint8_t *)key, (size_t)kn, hex);
        for (hi = 0u; hi < 32u; ++hi) hex_w[hi] = (WCHAR)hex[hi];
        hex_w[32] = L'\0';
        swprintf(mutex_name, 128, L"Local\\lnv_si_%ls", hex_w);
        swprintf(pipe_name, 128, L"\\\\.\\pipe\\lnv_si_%lu_%ls", (unsigned long)session_id, hex_w);

        int64_t deadline_ns = lnv_time_now_ns() + (int64_t)timeout_ms * 1000000ll;
        bool final_try = false;
        for (;;) {
            mh = CreateMutexW(&sa, TRUE, mutex_name);
            if (mh == NULL) {
                LocalFree(sd);
                return lnv_context_fail(ctx, LNV_ERR_IO, "%s: CreateMutexW failed (%lu)", fn,
                                        (unsigned long)GetLastError());
            }
            if (GetLastError() != ERROR_ALREADY_EXISTS) {
                break;
            }
            if (final_try) {
                CloseHandle(mh);
                LocalFree(sd);
                return lnv_context_fail(ctx, LNV_ERR_TIMEOUT, "%s: failed to forward args to primary instance", fn);
            }
            {
                bool sent_any = false;
                LnvResult r;
                CloseHandle(mh);
                r = lnv_si_forward_batched_(ctx, a, (uint32_t)GetCurrentProcessId(), argc, argv,
                                            working_dir, NULL, deadline_ns,
                                            lnv_si_win32_forward_, pipe_name, &sent_any);
                if (r == LNV_OK) {
                    LocalFree(sd);
                    *out_is_primary = false;
                    return LNV_OK;
                }
                if (r == LNV_ERR_NOT_FOUND && !sent_any) {
                    /* Primary may have just exited and released the mutex (N4 / KI-2200); re-try lock,
                     * allowing one final non-blocking lock check if retry sleep crossed the deadline. */
                    if (lnv_time_now_ns() >= deadline_ns) final_try = true;
                    continue;
                }
                LocalFree(sd);
                if (r == LNV_ERR_NOT_FOUND) r = sent_any ? LNV_ERR_IO : LNV_ERR_TIMEOUT;
                return lnv_context_fail(ctx, r, "%s: failed to forward args to primary instance", fn);
            }
        }

        inst = (LnvSingleInstance *)lnv_alloc(a, sizeof(*inst), LNV_ALIGNOF(LnvSingleInstance));
        if (inst == NULL) {
            ReleaseMutex(mh);
            CloseHandle(mh);
            LocalFree(sd);
            return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
        }
        memset(inst, 0, sizeof(*inst));
        inst->ctx = ctx;
        inst->allocator = a;
        inst->mutex_h = mh;
        for (int pi = 0; pi < LNV_SI_MAX_CONNS_; ++pi) inst->pipes[pi] = INVALID_HANDLE_VALUE;
        inst->user_sd = sd;
        wcscpy_s(inst->pipe_name, 128, pipe_name);
        inst->stop_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
        for (int pi = 0; pi < LNV_SI_MAX_CONNS_; ++pi) {
            inst->pipes[pi] = lnv_si_win32_create_pipe_(inst->pipe_name, &sa, pi == 0);
            if (inst->pipes[pi] == INVALID_HANDLE_VALUE) break;
        }
        if (inst->stop_ev == NULL || inst->pipes[LNV_SI_MAX_CONNS_ - 1] == INVALID_HANDLE_VALUE ||
            lnv_mutex_init(&inst->mu) != LNV_OK) {
            for (int pi = 0; pi < LNV_SI_MAX_CONNS_; ++pi) {
                if (inst->pipes[pi] != INVALID_HANDLE_VALUE) CloseHandle(inst->pipes[pi]);
            }
            if (inst->stop_ev != NULL) CloseHandle(inst->stop_ev);
            LocalFree(inst->user_sd);
            ReleaseMutex(inst->mutex_h);
            CloseHandle(inst->mutex_h);
            lnv_free(a, inst, sizeof(*inst), LNV_ALIGNOF(LnvSingleInstance));
            return lnv_context_fail(ctx, LNV_ERR_IO, "%s: failed to create single-instance pipe", fn);
        }
        inst->has_mu = true;
        if (lnv_cond_init(&inst->wake_cv) != LNV_OK) {
            lnv_mutex_destroy(&inst->mu);
            for (int pi = 0; pi < LNV_SI_MAX_CONNS_; ++pi) {
                if (inst->pipes[pi] != INVALID_HANDLE_VALUE) CloseHandle(inst->pipes[pi]);
            }
            CloseHandle(inst->stop_ev);
            LocalFree(inst->user_sd);
            ReleaseMutex(inst->mutex_h);
            CloseHandle(inst->mutex_h);
            lnv_free(a, inst, sizeof(*inst), LNV_ALIGNOF(LnvSingleInstance));
            return lnv_context_fail(ctx, LNV_ERR_IO, "%s: failed to create wake condition variable", fn);
        }
        inst->has_wake_cv = true;
        if (lnv_thread_create(a, lnv_si_win32_thread_, inst, "lnv-si", &inst->listener) != LNV_OK) {
            lnv_cond_destroy(&inst->wake_cv);
            lnv_mutex_destroy(&inst->mu);
            for (int pi = 0; pi < LNV_SI_MAX_CONNS_; ++pi) {
                if (inst->pipes[pi] != INVALID_HANDLE_VALUE) CloseHandle(inst->pipes[pi]);
            }
            CloseHandle(inst->stop_ev);
            LocalFree(inst->user_sd);
            ReleaseMutex(inst->mutex_h);
            CloseHandle(inst->mutex_h);
            lnv_free(a, inst, sizeof(*inst), LNV_ALIGNOF(LnvSingleInstance));
            return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: failed to start listener thread", fn);
        }
        *out_handle = inst;
        *out_is_primary = true;
        return LNV_OK;
    }

#else
    {
        char sock_path[128];
        char lock_path[128];
        const char *lock_base;
        int dir_fd = -1;
        int lock_fd;
        int lock_flags = O_CREAT | O_RDWR | O_NOFOLLOW;
        struct sockaddr_un addr;
        LnvResult pr = lnv_si_posix_paths_(desc->app_id, sock_path, lock_path, &dir_fd);
        if (pr != LNV_OK) {
            return lnv_context_fail(ctx, pr, "%s: single-instance socket path error", fn);
        }
        lock_base = strrchr(lock_path, '/');
        lock_base = (lock_base != NULL) ? (lock_base + 1) : lock_path;
#if defined(O_CLOEXEC)
        lock_flags |= O_CLOEXEC;
#endif
        {
            int64_t deadline_ns = lnv_time_now_ns() + (int64_t)timeout_ms * 1000000ll;
            bool final_try = false;
            char launch_tok[LNV_SINGLE_INSTANCE_MAX_TOKEN_BYTES + 1u];
            bool launch_tok_loaded = false;
            launch_tok[0] = '\0';
            for (;;) {
                int open_tries;
                int open_err = 0;
                lock_fd = -1;
                /* On macOS/XNU concurrent openat(O_CREAT|O_NOFOLLOW) can spuriously fail with
                 * EEXIST/ENOENT/EINTR/EAGAIN; retry transiently while failing closed on ELOOP. */
                for (open_tries = 0; open_tries < 5; ++open_tries) {
                    lock_fd = openat(dir_fd, lock_base, lock_flags, 0600);
                    if (lock_fd >= 0) break;
                    open_err = errno;
                    if (open_err != EINTR && open_err != EEXIST &&
                        open_err != ENOENT && open_err != EAGAIN) {
                        break;
                    }
                    lnv_sleep_ns(1000 * 1000ll);
                }
                if (lock_fd < 0) {
                    close(dir_fd);
                    return lnv_context_fail(ctx, LNV_ERR_IO, "%s: open lock failed (errno=%d)", fn, open_err);
                }
#if !defined(O_CLOEXEC)
                (void)fcntl(lock_fd, F_SETFD, FD_CLOEXEC);
#endif
                if (flock(lock_fd, LOCK_EX | LOCK_NB) == 0) {
                    close(dir_fd);
                    break;
                }
                {
                    const char *token;
                    bool sent_any = false;
                    LnvResult r;
                    int ferr = errno;
                    close(lock_fd);
                    if (ferr != EWOULDBLOCK && ferr != EAGAIN) {
                        close(dir_fd);
                        return lnv_context_fail(ctx, LNV_ERR_IO, "%s: flock failed", fn);
                    }
                    if (final_try) {
                        close(dir_fd);
                        return lnv_context_fail(ctx, LNV_ERR_TIMEOUT, "%s: failed to forward args to primary instance", fn);
                    }
                    /* Threat model: activation tokens are intentionally forwarded to the same-UID primary over the 0700-directory, O_NOFOLLOW-guarded AF_UNIX socket (RFC-0032 §1.5). */
                    if (!launch_tok_loaded) {
                        launch_tok_loaded = true;
                        lnv_si_consume_launch_token_(desc->app_id, launch_tok, sizeof(launch_tok));
                    }
                    token = launch_tok[0] != '\0' ? launch_tok : NULL;
                    r = lnv_si_forward_batched_(ctx, a, (uint32_t)getpid(), argc, argv, working_dir, token,
                                                deadline_ns, lnv_si_posix_forward_, sock_path, &sent_any);
                    if (r == LNV_OK) {
                        close(dir_fd);
                        *out_is_primary = false;
                        return LNV_OK;
                    }
                    if (r == LNV_ERR_NOT_FOUND && !sent_any) {
                        /* Primary may have just exited and released flock (N4 / KI-2200); re-try lock,
                         * allowing one final non-blocking check if retry sleep crossed the deadline. */
                        if (lnv_time_now_ns() >= deadline_ns) final_try = true;
                        continue;
                    }
                    close(dir_fd);
                    if (r == LNV_ERR_NOT_FOUND) r = sent_any ? LNV_ERR_IO : LNV_ERR_TIMEOUT;
                    return lnv_context_fail(ctx, r, "%s: failed to forward args to primary instance", fn);
                }
            }
        }

        inst = (LnvSingleInstance *)lnv_alloc(a, sizeof(*inst), LNV_ALIGNOF(LnvSingleInstance));
        if (inst == NULL) {
            close(lock_fd);
            return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
        }
        memset(inst, 0, sizeof(*inst));
        inst->ctx = ctx;
        inst->allocator = a;
        inst->lock_fd = lock_fd;
        inst->listen_fd = -1;
        inst->stop_pipe[0] = -1;
        inst->stop_pipe[1] = -1;
        {
            size_t sl = strlen(sock_path);
            size_t ll = strlen(lock_path);
            if (sl + 1u > sizeof(inst->sock_path) || ll + 1u > sizeof(inst->lock_path)) {
                close(lock_fd);
                lnv_free(a, inst, sizeof(*inst), LNV_ALIGNOF(LnvSingleInstance));
                return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED, "%s: socket/lock path too long", fn);
            }
            memcpy(inst->sock_path, sock_path, sl + 1u);
            memcpy(inst->lock_path, lock_path, ll + 1u);
        }

        if (pipe(inst->stop_pipe) != 0) {
            close(lock_fd);
            lnv_free(a, inst, sizeof(*inst), LNV_ALIGNOF(LnvSingleInstance));
            return lnv_context_fail(ctx, LNV_ERR_IO, "%s: pipe failed", fn);
        }
        (void)fcntl(inst->stop_pipe[0], F_SETFD, FD_CLOEXEC);
        (void)fcntl(inst->stop_pipe[1], F_SETFD, FD_CLOEXEC);

        inst->listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (inst->listen_fd < 0) {
            close(inst->stop_pipe[0]); close(inst->stop_pipe[1]); close(lock_fd);
            lnv_free(a, inst, sizeof(*inst), LNV_ALIGNOF(LnvSingleInstance));
            return lnv_context_fail(ctx, LNV_ERR_IO, "%s: socket failed", fn);
        }
        (void)fcntl(inst->listen_fd, F_SETFD, FD_CLOEXEC);
        {
            int lfl = fcntl(inst->listen_fd, F_GETFL, 0);
            if (lfl >= 0) (void)fcntl(inst->listen_fd, F_SETFL, lfl | O_NONBLOCK);
        }
        (void)unlink(inst->sock_path);
        memset(&addr, 0, sizeof(addr));
        addr.sun_family = AF_UNIX;
        memcpy(addr.sun_path, inst->sock_path, strlen(inst->sock_path) + 1u);
        if (bind(inst->listen_fd, (const struct sockaddr *)&addr, (socklen_t)sizeof(addr)) != 0 ||
            chmod(inst->sock_path, 0600) != 0 ||
            listen(inst->listen_fd, LNV_SI_MAX_CONNS_) != 0 ||
            lnv_mutex_init(&inst->mu) != LNV_OK) {
            close(inst->listen_fd);
            (void)unlink(inst->sock_path);
            close(inst->stop_pipe[0]); close(inst->stop_pipe[1]); close(lock_fd);
            lnv_free(a, inst, sizeof(*inst), LNV_ALIGNOF(LnvSingleInstance));
            return lnv_context_fail(ctx, LNV_ERR_IO, "%s: bind/listen failed", fn);
        }
        inst->has_mu = true;
        if (lnv_cond_init(&inst->wake_cv) != LNV_OK) {
            lnv_mutex_destroy(&inst->mu);
            close(inst->listen_fd);
            (void)unlink(inst->sock_path);
            close(inst->stop_pipe[0]); close(inst->stop_pipe[1]); close(lock_fd);
            lnv_free(a, inst, sizeof(*inst), LNV_ALIGNOF(LnvSingleInstance));
            return lnv_context_fail(ctx, LNV_ERR_IO, "%s: failed to create wake condition variable", fn);
        }
        inst->has_wake_cv = true;
        if (lnv_thread_create(a, lnv_si_posix_thread_, inst, "lnv-si", &inst->listener) != LNV_OK) {
            lnv_cond_destroy(&inst->wake_cv);
            lnv_mutex_destroy(&inst->mu);
            close(inst->listen_fd);
            (void)unlink(inst->sock_path);
            close(inst->stop_pipe[0]); close(inst->stop_pipe[1]); close(lock_fd);
            lnv_free(a, inst, sizeof(*inst), LNV_ALIGNOF(LnvSingleInstance));
            return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: failed to start listener thread", fn);
        }
        *out_handle = inst;
        *out_is_primary = true;
        return LNV_OK;
    }
#endif
}

LnvResult lnv_single_instance_attach_platform(LnvSingleInstance *inst, LnvPlatform *platform)
{
    static const char fn[] = "lnv_single_instance_attach_platform";
    LNV_VERIFY_ARG(inst != NULL);
    if (lnv_context_check_thread(inst->ctx) != LNV_OK) {
        return lnv_context_fail(inst->ctx, LNV_ERR_WRONG_THREAD, "%s: not context owner thread", fn);
    }
    if (platform != NULL && lnv_context_check_thread(platform->ctx) != LNV_OK) {
        return lnv_context_fail(inst->ctx, LNV_ERR_WRONG_THREAD, "%s: not platform owner thread", fn);
    }
    if (platform != NULL && platform->attached_si != NULL && platform->attached_si != inst) {
        lnv_si_clear_attached_platform_(platform->attached_si, platform);
        platform->attached_si = NULL;
    }
    lnv_mutex_lock(&inst->mu);
    if (inst->attached_platform != NULL && inst->attached_platform != platform) {
        inst->attached_platform->attached_si = NULL;
        inst->attached_platform = NULL;
#if !LNV_SI_ALWAYS_PRIMARY_
        lnv_si_wait_wake_idle_locked_(inst);
#endif
    }
    inst->attached_platform = platform;
    if (platform != NULL) {
        platform->attached_si = inst;
    }
    lnv_mutex_unlock(&inst->mu);
    if (platform != NULL) {
        lnv_si_drain_to_platform_(inst, platform);
    }
    return LNV_OK;
}

static void lnv_si_stop_listener_(LnvSingleInstance *inst)
{
    lnv_atomic_store_u32(&inst->stop, 1u, LNV_ORDER_RELEASE);
#if defined(_WIN32)
    if (inst->stop_ev != NULL) (void)SetEvent(inst->stop_ev);
#elif !LNV_SI_ALWAYS_PRIMARY_
    /* Unlink the rendezvous socket path before waking the listener so new connect() calls fail
     * immediately with ENOENT instead of entering a closing accept queue (KI-2200). */
    if (inst->sock_path[0] != '\0') {
        (void)unlink(inst->sock_path);
        inst->sock_path[0] = '\0';
    }
    if (inst->stop_pipe[1] >= 0) {
        unsigned char b = 1u;
        ssize_t wr = write(inst->stop_pipe[1], &b, 1u);
        (void)wr;
    }
#endif
    if (inst->listener != NULL) {
        lnv_thread_join(inst->listener);
        inst->listener = NULL;
    }
}

/* The batches belong to the listener: it ends first, and the calling thread has them from then on. */
void lnv_si_ingest_for_test_(LnvSingleInstance *inst, LnvSiMsg_ *msg)
{
#if !LNV_SI_ALWAYS_PRIMARY_
    if (inst == NULL || msg == NULL) return;
    lnv_si_stop_listener_(inst);
    lnv_si_ingest_msg_(inst, msg);
#else
    LNV_UNUSED(inst); LNV_UNUSED(msg);
#endif
}

void lnv_single_instance_destroy(LnvSingleInstance *inst)
{
    const LnvAllocator *a;
    uint32_t i;
    if (inst == NULL) return;
    a = inst->allocator;

    lnv_mutex_lock(&inst->mu);
    if (inst->attached_platform != NULL) {
        inst->attached_platform->attached_si = NULL;
        inst->attached_platform = NULL;
    }
#if !LNV_SI_ALWAYS_PRIMARY_
    lnv_si_wait_wake_idle_locked_(inst);
#endif
    lnv_mutex_unlock(&inst->mu);

    lnv_si_stop_listener_(inst);
#if !LNV_SI_ALWAYS_PRIMARY_
    {
        uint32_t delay_ms = lnv_atomic_load_u32(&lnv_si_test_destroy_delay_ms_, LNV_ORDER_ACQUIRE);
        if (delay_ms > 0u) lnv_sleep_ns((int64_t)delay_ms * LNV_NS_PER_MS);
    }
#endif
#if defined(_WIN32)
    for (i = 0u; i < (uint32_t)LNV_SI_MAX_CONNS_; ++i) {
        if (inst->pipes[i] != INVALID_HANDLE_VALUE) {
            CloseHandle(inst->pipes[i]);
            inst->pipes[i] = INVALID_HANDLE_VALUE;
        }
    }
    if (inst->stop_ev != NULL) CloseHandle(inst->stop_ev);
    if (inst->user_sd != NULL) LocalFree(inst->user_sd);
    if (inst->mutex_h != NULL) {
        (void)ReleaseMutex(inst->mutex_h);
        CloseHandle(inst->mutex_h);
    }
#elif !LNV_SI_ALWAYS_PRIMARY_
    if (inst->listen_fd >= 0) close(inst->listen_fd);
    if (inst->sock_path[0] != '\0') (void)unlink(inst->sock_path);
    if (inst->stop_pipe[0] >= 0) close(inst->stop_pipe[0]);
    if (inst->stop_pipe[1] >= 0) close(inst->stop_pipe[1]);
    if (inst->lock_fd >= 0) close(inst->lock_fd);
#endif
    for (i = 0u; i < LNV_SI_MAX_ASSEMBLIES_; ++i) {
        lnv_si_assembly_free_(a, &inst->assemblies[i]);
    }
    for (i = 0u; i < inst->pending_count; ++i) {
        lnv_si_msg_free_(a, &inst->pending[i]);
    }
    inst->pending_count = 0u;
    if (inst->has_wake_cv) lnv_cond_destroy(&inst->wake_cv);
    if (inst->has_mu) lnv_mutex_destroy(&inst->mu);
    lnv_free(a, inst, sizeof(*inst), LNV_ALIGNOF(LnvSingleInstance));
}
