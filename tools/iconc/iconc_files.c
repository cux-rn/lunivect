/*
 * iconc - PNG, ICO and ICNS files.
 * SPDX-License-Identifier: MIT
 *
 * The icon is in every copy of somebody's program, so the PNG files are made small: the filters of PNG, then LZ77 with codes made for the
 * picture (RFC 1950, RFC 1951, the PNG specification). The other two formats hold several pictures, most of them PNG files as they are.
 */
#include "iconc.h"

#include <stdlib.h>
#include <string.h>

/* ==== Bytes =================================================================================== */

void iconc_put(IcBytes *b, const void *data, size_t count)
{
    if (b->failed || count == 0u) return;
    if (count > b->room - b->count) {
        size_t room = b->room != 0u ? b->room : 4096u;
        unsigned char *more = NULL;
        while (room - b->count < count && room <= SIZE_MAX / 2u) room *= 2u;
        if (room - b->count >= count) more = (unsigned char *)realloc(b->data, room);
        if (more == NULL) {
            b->failed = true;
            return;
        }
        b->data = more;
        b->room = room;
    }
    memcpy(b->data + b->count, data, count);
    b->count += count;
}

void iconc_put_byte(IcBytes *b, uint32_t value)
{
    const unsigned char c = (unsigned char)value;
    iconc_put(b, &c, 1u);
}

void iconc_bytes_free(IcBytes *b)
{
    free(b->data);
    memset(b, 0, sizeof(*b));
}

static void ic_u32be(unsigned char *to, uint32_t v)
{
    to[0] = (unsigned char)(v >> 24);
    to[1] = (unsigned char)(v >> 16);
    to[2] = (unsigned char)(v >> 8);
    to[3] = (unsigned char)v;
}

static void ic_put_be(IcBytes *b, uint32_t v)
{
    unsigned char c[4];
    ic_u32be(c, v);
    iconc_put(b, c, 4u);
}

static void ic_put_le(IcBytes *b, uint32_t v, uint32_t bytes)
{
    uint32_t i;
    for (i = 0u; i < bytes; ++i) iconc_put_byte(b, v >> (i * 8u) & 0xFFu);
}

/* ==== Deflate ================================================================================= */

#define IC_LITERALS 286u
#define IC_DISTANCES 30u
#define IC_LENGTHS 19u
#define IC_WINDOW 32768u
#define IC_HASH_SIZE 32768u
#define IC_SYMBOLS 16384u          /* in one block */
#define IC_LONGEST 258u

typedef struct IcDeflate {
    IcBytes *out;
    uint32_t bits, bit_count;
    uint16_t symbol[IC_SYMBOLS];   /* a byte, or 256 + the length of something that is there already */
    uint16_t distance[IC_SYMBOLS]; /* 0: a byte */
    uint32_t count;
    int32_t head[IC_HASH_SIZE];
    int32_t before[IC_WINDOW];
} IcDeflate;

static const uint16_t k_length_base[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t k_length_bits[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t k_distance_base[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097,
                                             6145, 8193, 12289, 16385, 24577};

static uint32_t ic_length_code(uint32_t length)
{
    uint32_t i = 28u;
    while (k_length_base[i] > length) --i;
    return i;
}

static uint32_t ic_distance_code(uint32_t distance)
{
    uint32_t i = 29u;
    while (k_distance_base[i] > distance) --i;
    return i;
}

static uint32_t ic_distance_bits(uint32_t code) { return code < 4u ? 0u : code / 2u - 1u; }

static void ic_bits(IcDeflate *d, uint32_t value, uint32_t count)
{
    d->bits |= value << d->bit_count;
    d->bit_count += count;
    while (d->bit_count >= 8u) {
        iconc_put_byte(d->out, d->bits & 0xFFu);
        d->bits >>= 8;
        d->bit_count -= 8u;
    }
}

/* How many bits each symbol gets (Huffman), none more than `limit`. At least two symbols have to be used. */
static void ic_code_lengths(const uint32_t *used, uint32_t n, uint32_t limit, uint8_t *out)
{
    uint32_t weight[2u * IC_LITERALS], i;
    uint16_t parent[2u * IC_LITERALS];
    uint32_t scale = 0u;
    for (;;) {
        uint32_t nodes = n, longest = 0u;
        bool taken[2u * IC_LITERALS];
        memset(taken, 0, sizeof(taken));
        for (i = 0u; i < n; ++i) weight[i] = used[i] != 0u ? (used[i] >> scale) + (scale != 0u ? 1u : 0u) : 0u;
        for (;;) {                 /* the two that are used least become one */
            uint32_t a = UINT32_MAX, b = UINT32_MAX;
            for (i = 0u; i < nodes; ++i) {
                if (taken[i] || weight[i] == 0u) continue;
                if (a == UINT32_MAX || weight[i] < weight[a]) {
                    b = a;
                    a = i;
                } else if (b == UINT32_MAX || weight[i] < weight[b]) {
                    b = i;
                }
            }
            if (b == UINT32_MAX) {
                parent[a] = 0u;
                break;
            }
            taken[a] = taken[b] = true;
            weight[nodes] = weight[a] + weight[b];
            parent[a] = parent[b] = (uint16_t)nodes;
            nodes++;
        }
        for (i = 0u; i < n; ++i) {
            uint32_t at = i, len = 0u;
            if (used[i] != 0u) {
                while (at != nodes - 1u) {
                    at = parent[at];
                    len++;
                }
            }
            out[i] = (uint8_t)len;
            if (len > longest) longest = len;
        }
        if (longest <= limit) return;
        scale++;                   /* with numbers closer to each other the tree is less deep */
    }
}

/* The codes that belong to the lengths, with the first bit lowest. */
static void ic_codes(const uint8_t *lengths, uint32_t n, uint16_t *out)
{
    uint32_t count[16] = {0u}, next[16], code = 0u, i, k;
    for (i = 0u; i < n; ++i) count[lengths[i]]++;
    count[0] = 0u;
    for (i = 1u; i < 16u; ++i) {
        code = (code + count[i - 1u]) << 1;
        next[i] = code;
    }
    for (i = 0u; i < n; ++i) {
        uint32_t c = 0u, back = 0u;
        if (lengths[i] != 0u) c = next[lengths[i]]++;
        for (k = 0u; k < lengths[i]; ++k) back |= (c >> k & 1u) << (lengths[i] - 1u - k);
        out[i] = (uint16_t)back;
    }
}

static void ic_two_at_least(uint32_t *used)
{
    if (used[0] == 0u) used[0] = 1u;
    if (used[1] == 0u) used[1] = 1u;
}

/* The lengths of the codes, themselves written with a code: 16 = the last one again, 17 and 18 = many that are not used. */
static uint32_t ic_lengths_packed(const uint8_t *lengths, uint32_t n, uint8_t *symbol, uint8_t *extra)
{
    uint32_t i = 0u, count = 0u;
    while (i < n) {
        uint32_t run = 1u;
        while (i + run < n && lengths[i + run] == lengths[i]) run++;
        if (lengths[i] == 0u && run >= 3u) {
            if (run > 138u) run = 138u;
            symbol[count] = run < 11u ? 17u : 18u;
            extra[count++] = (uint8_t)(run - (run < 11u ? 3u : 11u));
        } else if (i != 0u && lengths[i] == lengths[i - 1u] && run >= 3u) {
            if (run > 6u) run = 6u;
            symbol[count] = 16u;
            extra[count++] = (uint8_t)(run - 3u);
        } else {
            run = 1u;
            symbol[count] = lengths[i];
            extra[count++] = 0u;
        }
        i += run;
    }
    return count;
}

static void ic_block(IcDeflate *d, bool last)
{
    static const uint8_t k_order[IC_LENGTHS] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    uint32_t literal_used[IC_LITERALS] = {0u}, distance_used[IC_DISTANCES] = {0u}, length_used[IC_LENGTHS] = {0u};
    uint8_t lengths[IC_LITERALS + IC_DISTANCES], length_lengths[IC_LENGTHS], symbol[IC_LITERALS + IC_DISTANCES], extra[IC_LITERALS + IC_DISTANCES];
    uint16_t literal_code[IC_LITERALS], distance_code[IC_DISTANCES], length_code[IC_LENGTHS];
    uint32_t i, packed, orders = IC_LENGTHS;
    for (i = 0u; i < d->count; ++i) {
        if (d->distance[i] == 0u) {
            literal_used[d->symbol[i]]++;
        } else {
            literal_used[257u + ic_length_code((uint32_t)d->symbol[i] - 256u)]++;
            distance_used[ic_distance_code(d->distance[i])]++;
        }
    }
    literal_used[256] = 1u;        /* the end of the block */
    ic_two_at_least(literal_used);
    ic_two_at_least(distance_used);
    ic_code_lengths(literal_used, IC_LITERALS, 15u, lengths);
    ic_code_lengths(distance_used, IC_DISTANCES, 15u, lengths + IC_LITERALS);
    ic_codes(lengths, IC_LITERALS, literal_code);
    ic_codes(lengths + IC_LITERALS, IC_DISTANCES, distance_code);
    packed = ic_lengths_packed(lengths, IC_LITERALS + IC_DISTANCES, symbol, extra);
    for (i = 0u; i < packed; ++i) length_used[symbol[i]]++;
    ic_two_at_least(length_used);
    ic_code_lengths(length_used, IC_LENGTHS, 7u, length_lengths);
    ic_codes(length_lengths, IC_LENGTHS, length_code);
    while (length_lengths[k_order[orders - 1u]] == 0u) orders--;

    ic_bits(d, last ? 1u : 0u, 1u);
    ic_bits(d, 2u, 2u);            /* codes of its own */
    ic_bits(d, IC_LITERALS - 257u, 5u);
    ic_bits(d, IC_DISTANCES - 1u, 5u);
    ic_bits(d, orders - 4u, 4u);
    for (i = 0u; i < orders; ++i) ic_bits(d, length_lengths[k_order[i]], 3u);
    for (i = 0u; i < packed; ++i) {
        ic_bits(d, length_code[symbol[i]], length_lengths[symbol[i]]);
        if (symbol[i] >= 16u) ic_bits(d, extra[i], symbol[i] == 16u ? 2u : symbol[i] == 17u ? 3u : 7u);
    }
    for (i = 0u; i < d->count; ++i) {
        uint32_t s = d->symbol[i], code;
        if (d->distance[i] == 0u) {
            ic_bits(d, literal_code[s], lengths[s]);
            continue;
        }
        code = ic_length_code(s - 256u);
        ic_bits(d, literal_code[257u + code], lengths[257u + code]);
        ic_bits(d, s - 256u - k_length_base[code], k_length_bits[code]);
        code = ic_distance_code(d->distance[i]);
        ic_bits(d, distance_code[code], lengths[IC_LITERALS + code]);
        ic_bits(d, d->distance[i] - k_distance_base[code], ic_distance_bits(code));
    }
    ic_bits(d, literal_code[256], lengths[256]);
    d->count = 0u;
}

static uint32_t ic_hash(const unsigned char *p) { return ((uint32_t)p[0] << 10 ^ (uint32_t)p[1] << 5 ^ p[2]) & (IC_HASH_SIZE - 1u); }

/* The longest stretch before `at` that is the same as what begins there; 0 if there is none of three bytes. */
static uint32_t ic_find(const IcDeflate *d, const unsigned char *data, size_t count, size_t at, uint32_t *out_distance)
{
    const uint32_t most = count - at < IC_LONGEST ? (uint32_t)(count - at) : IC_LONGEST;
    uint32_t best = 2u, tries = 256u;
    int32_t from;
    if (most < 3u) return 0u;
    for (from = d->head[ic_hash(data + at)]; from >= 0 && at - (size_t)from <= IC_WINDOW && tries != 0u; from = d->before[(size_t)from % IC_WINDOW], --tries) {
        const unsigned char *a = data + from, *b = data + at;
        uint32_t n = 0u;
        if (a[best < most ? best : most - 1u] != b[best < most ? best : most - 1u]) continue;
        while (n < most && a[n] == b[n]) n++;
        if (n <= best) continue;
        best = n;
        *out_distance = (uint32_t)(at - (size_t)from);
        if (n == most) break;
    }
    /* Three bytes from far away need more bits than the three bytes. */
    return best > 3u || (best == 3u && *out_distance <= 4096u) ? best : 0u;
}

static void ic_remember(IcDeflate *d, const unsigned char *data, size_t count, size_t at)
{
    uint32_t h;
    if (count - at < 3u) return;
    h = ic_hash(data + at);
    d->before[at % IC_WINDOW] = d->head[h];
    d->head[h] = (int32_t)at;
}

static void ic_symbol(IcDeflate *d, uint32_t symbol, uint32_t distance)
{
    d->symbol[d->count] = (uint16_t)symbol;
    d->distance[d->count++] = (uint16_t)distance;
    if (d->count == IC_SYMBOLS) ic_block(d, false);
}

/* A zlib stream. */
static void ic_zlib(IcBytes *b, const unsigned char *data, size_t count)
{
    IcDeflate *d = (IcDeflate *)malloc(sizeof(IcDeflate));
    uint32_t s1 = 1u, s2 = 0u, have = 0u, have_distance = 0u;
    size_t at = 0u, i;
    if (d == NULL || count > INT32_MAX) {
        b->failed = true;
        free(d);
        return;
    }
    d->out = b;
    d->bits = d->bit_count = d->count = 0u;
    memset(d->head, 0xFF, sizeof(d->head));
    memset(d->before, 0xFF, sizeof(d->before));
    iconc_put_byte(b, 0x78u);
    iconc_put_byte(b, 0xDAu);
    while (at < count) {
        uint32_t distance = have_distance, n = have, next_distance = 0u, next;
        if (n == 0u) n = ic_find(d, data, count, at, &distance);
        ic_remember(d, data, count, at);
        /* One byte further there may be a longer one. */
        next = n != 0u && n < IC_LONGEST && at + 1u < count ? ic_find(d, data, count, at + 1u, &next_distance) : 0u;
        have = have_distance = 0u;
        if (n == 0u || next > n) {
            ic_symbol(d, data[at++], 0u);
            have = next;
            have_distance = next_distance;
            continue;
        }
        ic_symbol(d, 256u + n, distance);
        for (i = 1u; i < n; ++i) ic_remember(d, data, count, at + i);
        at += n;
    }
    ic_block(d, true);
    if (d->bit_count != 0u) ic_bits(d, 0u, 8u - d->bit_count);
    for (i = 0u; i < count; ++i) {
        s1 = (s1 + data[i]) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }
    ic_put_be(b, s2 << 16 | s1);
    free(d);
}

/* ==== PNG ===================================================================================== */

static uint32_t ic_crc(const unsigned char *data, size_t count)
{
    uint32_t c = 0xFFFFFFFFu, k;
    size_t i;
    for (i = 0u; i < count; ++i) {
        c ^= data[i];
        for (k = 0u; k < 8u; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

/* What follows a chunk's `data`, which begins at `from` in `b` with its four letters. */
static void ic_chunk_end(IcBytes *b, size_t from)
{
    if (b->failed) return;
    ic_u32be(b->data + from - 4u, (uint32_t)(b->count - from - 4u));
    ic_put_be(b, ic_crc(b->data + from, b->count - from));
}

static size_t ic_chunk(IcBytes *b, const char *name)
{
    ic_put_be(b, 0u);
    iconc_put(b, name, 4u);
    return b->count - 4u;
}

static unsigned char ic_filtered(uint32_t filter, int here, int left, int up, int corner)
{
    const int p = left + up - corner, a = abs(p - left), c = abs(p - up), e = abs(p - corner);
    switch (filter) {
    case 1u: return (unsigned char)(here - left);
    case 2u: return (unsigned char)(here - up);
    case 3u: return (unsigned char)(here - (left + up) / 2);
    case 4u: return (unsigned char)(here - (a <= c && a <= e ? left : c <= e ? up : corner));
    default: return (unsigned char)here;
    }
}

void iconc_png(IcBytes *b, const unsigned char *rgba, uint32_t size, bool opaque)
{
    static const unsigned char k_begin[8] = {0x89u, 'P', 'N', 'G', '\r', '\n', 0x1Au, '\n'};
    const uint32_t step = opaque ? 3u : 4u;
    const size_t row = (size_t)size * step;
    unsigned char *raw = (unsigned char *)malloc((row + 1u) * size), *lines = (unsigned char *)calloc(row * 2u, 1u);
    size_t at, x;
    uint32_t y, f;
    if (raw == NULL || lines == NULL) b->failed = true;
    for (y = 0u; y < size && !b->failed; ++y) {
        unsigned char *now = lines + (y % 2u) * row, *up = lines + ((y + 1u) % 2u) * row, *to = raw + y * (row + 1u);
        uint64_t least = UINT64_MAX;
        uint32_t best = 0u;
        for (x = 0u; x < size; ++x) memcpy(now + x * step, rgba + ((size_t)y * size + x) * 4u, step);
        for (f = 0u; f < 5u; ++f) {      /* the filter that leaves the smallest numbers */
            uint64_t sum = 0u;
            for (x = 0u; x < row; ++x) {
                const unsigned char v = ic_filtered(f, now[x], x >= step ? now[x - step] : 0, up[x], x >= step ? up[x - step] : 0);
                sum += v < 128u ? v : 256u - v;
            }
            if (sum < least) {
                least = sum;
                best = f;
            }
        }
        to[0] = (unsigned char)best;
        for (x = 0u; x < row; ++x) to[x + 1u] = ic_filtered(best, now[x], x >= step ? now[x - step] : 0, up[x], x >= step ? up[x - step] : 0);
    }
    iconc_put(b, k_begin, sizeof(k_begin));
    at = ic_chunk(b, "IHDR");
    ic_put_be(b, size);
    ic_put_be(b, size);
    iconc_put_byte(b, 8u);
    iconc_put_byte(b, opaque ? 2u : 6u);
    ic_put_le(b, 0u, 3u);
    ic_chunk_end(b, at);
    at = ic_chunk(b, "sRGB");
    iconc_put_byte(b, 0u);
    ic_chunk_end(b, at);
    at = ic_chunk(b, "IDAT");
    if (!b->failed) ic_zlib(b, raw, (row + 1u) * size);
    ic_chunk_end(b, at);
    at = ic_chunk(b, "IEND");
    ic_chunk_end(b, at);
    free(raw);
    free(lines);
}

/* ==== ICO ===================================================================================== */

/* The picture as Windows has had it since 3.0: rows from below, blue first, and after them one bit for each pixel that is not there. */
static void ic_bmp(IcBytes *b, const unsigned char *rgba, uint32_t size)
{
    const uint32_t mask_row = (size + 31u) / 32u * 4u;
    uint32_t x, y;
    ic_put_le(b, 40u, 4u);
    ic_put_le(b, size, 4u);
    ic_put_le(b, size * 2u, 4u);   /* with the bits */
    ic_put_le(b, 1u, 2u);
    ic_put_le(b, 32u, 2u);
    ic_put_le(b, 0u, 4u);
    ic_put_le(b, size * size * 4u + mask_row * size, 4u);
    for (x = 0u; x < 4u; ++x) ic_put_le(b, 0u, 4u);
    for (y = size; y-- > 0u;) {
        for (x = 0u; x < size; ++x) {
            const unsigned char *p = rgba + ((size_t)y * size + x) * 4u;
            unsigned char bgra[4];
            bgra[0] = p[2];
            bgra[1] = p[1];
            bgra[2] = p[0];
            bgra[3] = p[3];
            iconc_put(b, bgra, 4u);
        }
    }
    for (y = size; y-- > 0u;) {
        for (x = 0u; x < mask_row; ++x) {
            uint32_t bits = 0u, k;
            for (k = 0u; k < 8u; ++k) {
                if (x * 8u + k < size && rgba[((size_t)y * size + x * 8u + k) * 4u + 3u] == 0u) bits |= 0x80u >> k;
            }
            iconc_put_byte(b, bits);
        }
    }
}

void iconc_ico(IcBytes *b, IcPicture picture, void *user)
{
    static const uint16_t k_sizes[] = {16u, 20u, 24u, 32u, 40u, 48u, 64u, 256u};
    const size_t begin = b->count;
    uint32_t i;
    ic_put_le(b, 0u, 2u);
    ic_put_le(b, 1u, 2u);
    ic_put_le(b, LNV_ARRAY_COUNT(k_sizes), 2u);
    for (i = 0u; i < LNV_ARRAY_COUNT(k_sizes); ++i) {
        iconc_put_byte(b, k_sizes[i] & 0xFFu);      /* 256 is written as 0 */
        iconc_put_byte(b, k_sizes[i] & 0xFFu);
        ic_put_le(b, 0u, 2u);
        ic_put_le(b, 1u, 2u);
        ic_put_le(b, 32u, 2u);
        ic_put_le(b, 0u, 8u / 2u);
        ic_put_le(b, 0u, 8u / 2u);
    }
    for (i = 0u; i < LNV_ARRAY_COUNT(k_sizes) && !b->failed; ++i) {
        const unsigned char *rgba = picture(user, k_sizes[i]);
        const size_t from = b->count, entry = begin + 6u + (size_t)i * 16u;
        uint32_t k;
        if (rgba == NULL) b->failed = true;
        else if (k_sizes[i] >= 256u) iconc_png(b, rgba, k_sizes[i], false);
        else ic_bmp(b, rgba, k_sizes[i]);
        for (k = 0u; k < 4u && !b->failed; ++k) {
            b->data[entry + 8u + k] = (unsigned char)((b->count - from) >> (k * 8u));
            b->data[entry + 12u + k] = (unsigned char)((from - begin) >> (k * 8u));
        }
    }
}

/* ==== ICNS ==================================================================================== */

/* One channel, packed: n < 128: n + 1 bytes as they are; otherwise the next byte n - 125 times. */
static void ic_packed(IcBytes *b, const unsigned char *from, size_t count)
{
    size_t i = 0u;
    while (i < count) {
        size_t n = 1u, k;
        while (n < 130u && i + n < count && from[(i + n) * 4u] == from[i * 4u]) n++;
        if (n >= 3u) {
            iconc_put_byte(b, (uint32_t)n + 125u);
            iconc_put_byte(b, from[i * 4u]);
            i += n;
            continue;
        }
        for (n = 1u; n < 128u && i + n < count; ++n) {
            if (i + n + 2u < count && from[(i + n) * 4u] == from[(i + n + 1u) * 4u] && from[(i + n) * 4u] == from[(i + n + 2u) * 4u]) break;
        }
        iconc_put_byte(b, (uint32_t)n - 1u);
        for (k = 0u; k < n; ++k) iconc_put_byte(b, from[(i + k) * 4u]);
        i += n;
    }
}

void iconc_icns(IcBytes *b, IcPicture picture, void *user)
{
    /* The two smallest are not PNG files: macOS shows those wrong in some places. The others are there for screens with one pixel for a
     * point and with four: 32 pixels are 16 points, and so on. */
    static const struct { char name[5]; uint16_t size; } k_parts[] = {{"ic04", 16u}, {"ic05", 32u}, {"ic11", 32u}, {"ic12", 64u}, {"ic07", 128u}, {"ic13", 256u},
                                                                      {"ic08", 256u}, {"ic14", 512u}, {"ic09", 512u}, {"ic10", 1024u}};
    const size_t begin = b->count;
    uint32_t i;
    iconc_put(b, "icns", 4u);
    ic_put_be(b, 0u);
    for (i = 0u; i < LNV_ARRAY_COUNT(k_parts) && !b->failed; ++i) {
        const uint32_t size = k_parts[i].size;
        const unsigned char *rgba = picture(user, size);
        const size_t from = b->count;
        if (rgba == NULL) {
            b->failed = true;
            return;
        }
        iconc_put(b, k_parts[i].name, 4u);
        ic_put_be(b, 0u);
        if (i < 2u) {
            static const uint8_t k_order[4] = {3u, 0u, 1u, 2u};
            uint32_t k;
            iconc_put(b, "ARGB", 4u);
            for (k = 0u; k < 4u; ++k) ic_packed(b, rgba + k_order[k], (size_t)size * size);
        } else {
            iconc_png(b, rgba, size, false);
        }
        if (!b->failed) ic_u32be(b->data + from + 4u, (uint32_t)(b->count - from));
    }
    if (!b->failed) ic_u32be(b->data + begin + 4u, (uint32_t)(b->count - begin));
}
