/*
 * Lunivect Core - types of files by name and by contents (RFC-0039 section 7).
 * SPDX-License-Identifier: MIT
 *
 * The tables are read-only data without pointers. To add a type: one line in MIME_TYPES_, one for each extension (sorted), and
 * one in mime_headers_ or in mime_sniff_; tests/unit/test_mime.c has the complete list once more.
 */
#include "lunivect/core/mime.h"

#include "lunivect/core/file_path.h"

#include <string.h>

/* ==== Names of types ================================================================== */

#define MIME_TYPES_(X)                                                                                                  \
    X(png, "image/png") X(jpeg, "image/jpeg") X(gif, "image/gif") X(webp, "image/webp") X(bmp, "image/bmp")             \
    X(ico, "image/vnd.microsoft.icon") X(tiff, "image/tiff") X(avif, "image/avif") X(heic, "image/heic")                \
    X(heif, "image/heif") X(svg, "image/svg+xml")                                                                       \
    X(wav, "audio/vnd.wave") X(flac, "audio/flac") X(mp3, "audio/mpeg") X(ogg, "audio/ogg") X(aac, "audio/aac")         \
    X(m4a, "audio/mp4") X(mka, "audio/matroska")                                                                        \
    X(ogv, "video/ogg") X(mp4, "video/mp4") X(mov, "video/quicktime") X(mkv, "video/matroska") X(webm, "video/webm")    \
    X(avi, "video/vnd.avi") X(ivf, "video/x-ivf")                                                                       \
    X(ttf, "font/ttf") X(otf, "font/otf") X(ttc, "font/collection") X(woff, "font/woff") X(woff2, "font/woff2")         \
    X(gltf, "model/gltf+json") X(glb, "model/gltf-binary") X(obj, "model/obj") X(mtl, "model/mtl")                      \
    X(zip, "application/zip") X(sevenz, "application/x-7z-compressed") X(rar, "application/vnd.rar")                    \
    X(gzip, "application/gzip") X(xz, "application/x-xz") X(bzip2, "application/x-bzip2")                               \
    X(zstd, "application/zstd") X(tar, "application/x-tar") X(pdf, "application/pdf")                                   \
    X(docx, "application/vnd.openxmlformats-officedocument.wordprocessingml.document")                                  \
    X(xlsx, "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet")                                        \
    X(pptx, "application/vnd.openxmlformats-officedocument.presentationml.presentation")                                \
    X(ole, "application/x-ole-storage") X(doc, "application/msword") X(xls, "application/vnd.ms-excel")                 \
    X(ppt, "application/vnd.ms-powerpoint") X(odt, "application/vnd.oasis.opendocument.text")                           \
    X(ods, "application/vnd.oasis.opendocument.spreadsheet")                                                            \
    X(odp, "application/vnd.oasis.opendocument.presentation") X(epub, "application/epub+zip")                           \
    X(text, "text/plain") X(markdown, "text/markdown") X(csv, "text/csv") X(html, "text/html") X(css, "text/css")       \
    X(js, "text/javascript") X(vtt, "text/vtt") X(srt, "application/x-subrip") X(json, "application/json")              \
    X(xml, "application/xml") X(yaml, "application/yaml")

typedef struct MimeNames_ {
    char none[1];               /* so that no type is at 0 */
#define MIME_FIELD_(id, name) char id[sizeof(name)];
    MIME_TYPES_(MIME_FIELD_)
#undef MIME_FIELD_
} MimeNames_;

static const MimeNames_ mime_names_ = {
    "",
#define MIME_VALUE_(id, name) name,
    MIME_TYPES_(MIME_VALUE_)
#undef MIME_VALUE_
};

/* A type is the place of its name in there; 0: none. */
#define MIME_(id) ((uint16_t)offsetof(MimeNames_, id))

static const char *mime_text_(uint16_t type) { return type != 0u ? (const char *)&mime_names_ + type : NULL; }

/* ==== Extensions ====================================================================== */

/* What the contents of a file can say that leaves the exact type to the name. */
typedef enum MimeOpen_ {
    MIME_EXACT_, MIME_IN_TEXT_, MIME_IN_ZIP_, MIME_IN_OLE_, MIME_IN_MP4_, MIME_IN_OGG_, MIME_IN_MATROSKA_,
    MIME_IN_ID3_,               /* a tag in front of the sound; only found, for the three behind it */
    MIME_IS_FLAC_,
    MIME_WEAK_MP3_, MIME_WEAK_AAC_, MIME_WEAK_MOV_      /* headers that are too short to believe without the name */
} MimeOpen_;

typedef struct MimeExtension_ {
    char text[5];               /* in lower case, filled up with zeros */
    uint8_t open;               /* MimeOpen_ */
    uint16_t type;
} MimeExtension_;

static const MimeExtension_ mime_extensions_[] = {    /* sorted */
    {{'7', 'z'}, MIME_EXACT_, MIME_(sevenz)},
    {{'a', 'a', 'c'}, MIME_WEAK_AAC_, MIME_(aac)},
    {{'a', 'v', 'i'}, MIME_EXACT_, MIME_(avi)},
    {{'a', 'v', 'i', 'f'}, MIME_EXACT_, MIME_(avif)},
    {{'b', 'm', 'p'}, MIME_EXACT_, MIME_(bmp)},
    {{'b', 'z', '2'}, MIME_EXACT_, MIME_(bzip2)},
    {{'c', 's', 's'}, MIME_IN_TEXT_, MIME_(css)},
    {{'c', 's', 'v'}, MIME_IN_TEXT_, MIME_(csv)},
    {{'d', 'o', 'c'}, MIME_IN_OLE_, MIME_(doc)},
    {{'d', 'o', 'c', 'x'}, MIME_IN_ZIP_, MIME_(docx)},
    {{'e', 'p', 'u', 'b'}, MIME_IN_ZIP_, MIME_(epub)},
    {{'f', 'l', 'a', 'c'}, MIME_IS_FLAC_, MIME_(flac)},
    {{'g', 'i', 'f'}, MIME_EXACT_, MIME_(gif)},
    {{'g', 'l', 'b'}, MIME_EXACT_, MIME_(glb)},
    {{'g', 'l', 't', 'f'}, MIME_IN_TEXT_, MIME_(gltf)},
    {{'g', 'z'}, MIME_EXACT_, MIME_(gzip)},
    {{'h', 'e', 'i', 'c'}, MIME_EXACT_, MIME_(heic)},
    {{'h', 'e', 'i', 'f'}, MIME_EXACT_, MIME_(heif)},
    {{'h', 't', 'm'}, MIME_IN_TEXT_, MIME_(html)},
    {{'h', 't', 'm', 'l'}, MIME_IN_TEXT_, MIME_(html)},
    {{'i', 'c', 'o'}, MIME_EXACT_, MIME_(ico)},
    {{'i', 'v', 'f'}, MIME_EXACT_, MIME_(ivf)},
    {{'j', 'f', 'i', 'f'}, MIME_EXACT_, MIME_(jpeg)},
    {{'j', 'p', 'e', 'g'}, MIME_EXACT_, MIME_(jpeg)},
    {{'j', 'p', 'g'}, MIME_EXACT_, MIME_(jpeg)},
    {{'j', 's'}, MIME_IN_TEXT_, MIME_(js)},
    {{'j', 's', 'o', 'n'}, MIME_IN_TEXT_, MIME_(json)},
    {{'l', 'o', 'g'}, MIME_EXACT_, MIME_(text)},
    {{'m', '4', 'a'}, MIME_IN_MP4_, MIME_(m4a)},
    {{'m', '4', 'b'}, MIME_IN_MP4_, MIME_(m4a)},
    {{'m', '4', 'v'}, MIME_EXACT_, MIME_(mp4)},
    {{'m', 'd'}, MIME_IN_TEXT_, MIME_(markdown)},
    {{'m', 'j', 's'}, MIME_IN_TEXT_, MIME_(js)},
    {{'m', 'k', 'a'}, MIME_IN_MATROSKA_, MIME_(mka)},
    {{'m', 'k', 'v'}, MIME_EXACT_, MIME_(mkv)},
    {{'m', 'o', 'v'}, MIME_WEAK_MOV_, MIME_(mov)},
    {{'m', 'p', '3'}, MIME_WEAK_MP3_, MIME_(mp3)},
    {{'m', 'p', '4'}, MIME_EXACT_, MIME_(mp4)},
    {{'m', 't', 'l'}, MIME_IN_TEXT_, MIME_(mtl)},
    {{'o', 'b', 'j'}, MIME_IN_TEXT_, MIME_(obj)},
    {{'o', 'd', 'p'}, MIME_IN_ZIP_, MIME_(odp)},
    {{'o', 'd', 's'}, MIME_IN_ZIP_, MIME_(ods)},
    {{'o', 'd', 't'}, MIME_IN_ZIP_, MIME_(odt)},
    {{'o', 'g', 'a'}, MIME_EXACT_, MIME_(ogg)},
    {{'o', 'g', 'g'}, MIME_EXACT_, MIME_(ogg)},
    {{'o', 'g', 'v'}, MIME_IN_OGG_, MIME_(ogv)},
    {{'o', 'p', 'u', 's'}, MIME_EXACT_, MIME_(ogg)},
    {{'o', 't', 'f'}, MIME_EXACT_, MIME_(otf)},
    {{'p', 'd', 'f'}, MIME_EXACT_, MIME_(pdf)},
    {{'p', 'n', 'g'}, MIME_EXACT_, MIME_(png)},
    {{'p', 'p', 't'}, MIME_IN_OLE_, MIME_(ppt)},
    {{'p', 'p', 't', 'x'}, MIME_IN_ZIP_, MIME_(pptx)},
    {{'r', 'a', 'r'}, MIME_EXACT_, MIME_(rar)},
    {{'s', 'r', 't'}, MIME_IN_TEXT_, MIME_(srt)},
    {{'s', 'v', 'g'}, MIME_IN_TEXT_, MIME_(svg)},
    {{'t', 'a', 'r'}, MIME_EXACT_, MIME_(tar)},
    {{'t', 'g', 'z'}, MIME_EXACT_, MIME_(gzip)},
    {{'t', 'i', 'f'}, MIME_EXACT_, MIME_(tiff)},
    {{'t', 'i', 'f', 'f'}, MIME_EXACT_, MIME_(tiff)},
    {{'t', 't', 'c'}, MIME_EXACT_, MIME_(ttc)},
    {{'t', 't', 'f'}, MIME_EXACT_, MIME_(ttf)},
    {{'t', 'x', 't'}, MIME_EXACT_, MIME_(text)},
    {{'v', 't', 't'}, MIME_IN_TEXT_, MIME_(vtt)},
    {{'w', 'a', 'v'}, MIME_EXACT_, MIME_(wav)},
    {{'w', 'e', 'b', 'm'}, MIME_EXACT_, MIME_(webm)},
    {{'w', 'e', 'b', 'p'}, MIME_EXACT_, MIME_(webp)},
    {{'w', 'o', 'f', 'f'}, MIME_EXACT_, MIME_(woff)},
    {{'w', 'o', 'f', 'f', '2'}, MIME_EXACT_, MIME_(woff2)},
    {{'x', 'l', 's'}, MIME_IN_OLE_, MIME_(xls)},
    {{'x', 'l', 's', 'x'}, MIME_IN_ZIP_, MIME_(xlsx)},
    {{'x', 'm', 'l'}, MIME_IN_TEXT_, MIME_(xml)},
    {{'x', 'z'}, MIME_EXACT_, MIME_(xz)},
    {{'y', 'a', 'm', 'l'}, MIME_IN_TEXT_, MIME_(yaml)},
    {{'y', 'm', 'l'}, MIME_IN_TEXT_, MIME_(yaml)},
    {{'z', 'i', 'p'}, MIME_EXACT_, MIME_(zip)},
    {{'z', 's', 't'}, MIME_EXACT_, MIME_(zstd)}};

static const MimeExtension_ *mime_by_name_(LnvStr name)
{
    const LnvStr extension = lnv_file_path_extension(name);
    char key[sizeof(mime_extensions_[0].text)] = {0};
    size_t i, low = 0u, high = LNV_ARRAY_COUNT(mime_extensions_);
    if (extension.len == 0u || extension.len > sizeof(key)) return NULL;
    for (i = 0u; i < extension.len; ++i) {
        const char c = extension.ptr[i];
        if (c == '\0') return NULL;
        key[i] = c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
    }
    while (low < high) {
        const size_t middle = (low + high) / 2u;
        const int order = memcmp(key, mime_extensions_[middle].text, sizeof(key));
        if (order == 0) return &mime_extensions_[middle];
        if (order < 0) high = middle;
        else low = middle + 1u;
    }
    return NULL;
}

const char *lnv_mime_from_name(LnvStr name)
{
    const MimeExtension_ *const e = mime_by_name_(name);
    return e != NULL ? mime_text_(e->type) : NULL;
}

/* ==== Contents ======================================================================== */

typedef struct MimeBytes_ {
    const unsigned char *p;
    size_t size;                /* not more than LNV_MIME_SNIFF_BYTES */
} MimeBytes_;

static bool mime_has_(const MimeBytes_ *b, size_t at, const char *bytes, size_t count)
{
    return at + count <= b->size && memcmp(b->p + at, bytes, count) == 0;
}
#define MIME_HAS_(b, at, text) mime_has_(b, at, text, sizeof(text) - 1u)

/* Files with a byte that no text has (WHATWG MIME Sniffing, "binary data byte"), so a word at the start of a text is not taken
 * for one of these. */
typedef struct MimeHeader_ {
    char bytes[8];
    uint8_t count;
    uint8_t open;               /* MimeOpen_ */
    uint16_t at;
    uint16_t type;
} MimeHeader_;

static const MimeHeader_ mime_headers_[] = {
    {{'\x89', 'P', 'N', 'G', '\r', '\n', '\x1A', '\n'}, 8u, MIME_EXACT_, 0u, MIME_(png)},
    {{'\xFF', '\xD8', '\xFF'}, 3u, MIME_EXACT_, 0u, MIME_(jpeg)},
    {{'G', 'I', 'F', '8', '7', 'a'}, 6u, MIME_EXACT_, 0u, MIME_(gif)},
    {{'G', 'I', 'F', '8', '9', 'a'}, 6u, MIME_EXACT_, 0u, MIME_(gif)},
    {{0, 0, 1, 0}, 4u, MIME_EXACT_, 0u, MIME_(ico)},
    {{'I', 'I', '*', 0}, 4u, MIME_EXACT_, 0u, MIME_(tiff)},
    {{'I', 'I', '+', 0}, 4u, MIME_EXACT_, 0u, MIME_(tiff)},
    {{'M', 'M', 0, '*'}, 4u, MIME_EXACT_, 0u, MIME_(tiff)},
    {{'M', 'M', 0, '+'}, 4u, MIME_EXACT_, 0u, MIME_(tiff)},
    {{'f', 'L', 'a', 'C'}, 4u, MIME_EXACT_, 0u, MIME_(flac)},
    {{'D', 'K', 'I', 'F'}, 4u, MIME_EXACT_, 0u, MIME_(ivf)},
    {{0, 1, 0, 0}, 4u, MIME_EXACT_, 0u, MIME_(ttf)},
    {{'O', 'T', 'T', 'O'}, 4u, MIME_EXACT_, 0u, MIME_(otf)},
    {{'t', 't', 'c', 'f'}, 4u, MIME_EXACT_, 0u, MIME_(ttc)},
    {{'w', 'O', 'F', 'F'}, 4u, MIME_EXACT_, 0u, MIME_(woff)},
    {{'w', 'O', 'F', '2'}, 4u, MIME_EXACT_, 0u, MIME_(woff2)},
    {{'g', 'l', 'T', 'F'}, 4u, MIME_EXACT_, 0u, MIME_(glb)},
    {{'P', 'K', 3, 4}, 4u, MIME_IN_ZIP_, 0u, MIME_(zip)},
    {{'P', 'K', 5, 6}, 4u, MIME_IN_ZIP_, 0u, MIME_(zip)},
    {{'7', 'z', '\xBC', '\xAF', '\x27', '\x1C'}, 6u, MIME_EXACT_, 0u, MIME_(sevenz)},
    {{'R', 'a', 'r', '!', '\x1A', 7}, 6u, MIME_EXACT_, 0u, MIME_(rar)},
    {{'\x1F', '\x8B', 8}, 3u, MIME_EXACT_, 0u, MIME_(gzip)},
    {{'\xFD', '7', 'z', 'X', 'Z', 0}, 6u, MIME_EXACT_, 0u, MIME_(xz)},
    {{'\x28', '\xB5', '\x2F', '\xFD'}, 4u, MIME_EXACT_, 0u, MIME_(zstd)},
    {{'\xD0', '\xCF', '\x11', '\xE0', '\xA1', '\xB1', '\x1A', '\xE1'}, 8u, MIME_IN_OLE_, 0u, MIME_(ole)},
    {{'u', 's', 't', 'a', 'r'}, 5u, MIME_EXACT_, 257u, MIME_(tar)}};

static bool mime_is_text_(const MimeBytes_ *b)
{
    size_t i;
    if (MIME_HAS_(b, 0u, "\xEF\xBB\xBF") || MIME_HAS_(b, 0u, "\xFF\xFE") || MIME_HAS_(b, 0u, "\xFE\xFF")) return true;
    for (i = 0u; i < b->size; ++i) {
        const unsigned c = b->p[i];
        if (c < 0x20u && (c < 9u || c == 0x0Bu || (c > 0x0Du && c != 0x1Bu))) return false;
    }
    return true;
}

/* An MP4 file and its relatives: the names of what it follows, first the most important one. */
static uint16_t mime_mp4_(const MimeBytes_ *b, uint8_t *open)
{
    size_t end = (size_t)b->p[2] << 8 | b->p[3], at;
    if ((b->p[0] | b->p[1]) != 0u || end > b->size) end = b->size;
    if (b->size < 12u || MIME_HAS_(b, 8u, "crx ")) return 0u;      /* a photo of a Canon camera, which also says "isom" */
    if (MIME_HAS_(b, 8u, "qt  ")) return MIME_(mov);
    if (MIME_HAS_(b, 8u, "M4A ") || MIME_HAS_(b, 8u, "M4B ")) return MIME_(m4a);
    for (at = 8u; at == 8u || at + 4u <= end; at += at == 8u ? 8u : 4u) {
        if (MIME_HAS_(b, at, "avif") || MIME_HAS_(b, at, "avis")) return MIME_(avif);
        if (MIME_HAS_(b, at, "heic") || MIME_HAS_(b, at, "heix")) return MIME_(heic);
    }
    if (MIME_HAS_(b, 8u, "mif1") || MIME_HAS_(b, 8u, "msf1")) return MIME_(heif);
    *open = MIME_IN_MP4_;
    return MIME_(mp4);
}

/* EPUB and OpenDocument have a first file with nothing but the name of their type in it, not compressed. */
static uint16_t mime_zip_(const MimeBytes_ *b)
{
    static const uint16_t types[] = {MIME_(epub), MIME_(odt), MIME_(ods), MIME_(odp)};
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(types); ++i) {
        const char *const name = mime_text_(types[i]);
        const size_t len = strlen(name);
        if (MIME_HAS_(b, 30u, "mimetype") && mime_has_(b, 38u, name, len) && MIME_HAS_(b, 38u + len, "PK")) return types[i];
    }
    return 0u;
}

static uint16_t mime_binary_(const MimeBytes_ *b, uint8_t *open)
{
    const unsigned char *const p = b->p;
    uint16_t type;
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(mime_headers_); ++i) {
        const MimeHeader_ *const h = &mime_headers_[i];
        if (!mime_has_(b, h->at, h->bytes, h->count)) continue;
        type = h->open == MIME_IN_ZIP_ ? mime_zip_(b) : 0u;
        if (type != 0u) return type;
        *open = h->open;
        return h->type;
    }
    if (MIME_HAS_(b, 4u, "ftyp")) return mime_mp4_(b, open);
    if (MIME_HAS_(b, 0u, "RIFF") || MIME_HAS_(b, 0u, "RIFX") || MIME_HAS_(b, 0u, "RF64")) {
        if (MIME_HAS_(b, 8u, "WAVE")) return MIME_(wav);
        if (p[3] == 'F' && MIME_HAS_(b, 8u, "WEBP")) return MIME_(webp);
        return p[3] == 'F' && MIME_HAS_(b, 8u, "AVI ") ? MIME_(avi) : 0u;
    }
    if (MIME_HAS_(b, 0u, "OggS")) {
        if (MIME_HAS_(b, 28u, "\x80theora")) return MIME_(ogv);
        *open = MIME_IN_OGG_;
        return MIME_(ogg);
    }
    if (MIME_HAS_(b, 0u, "\x1A\x45\xDF\xA3")) {
        for (i = 4u; i < b->size; ++i) {
            if (MIME_HAS_(b, i, "\x42\x82\x84webm")) return MIME_(webm);
        }
        *open = MIME_IN_MATROSKA_;
        return MIME_(mkv);
    }
    if (MIME_HAS_(b, 0u, "ID3") && b->size > 3u && p[3] < 0xFFu) {
        *open = MIME_IN_ID3_;
        return MIME_(mp3);
    }
    if (MIME_HAS_(b, 0u, "BZh") && b->size > 3u && p[3] >= '1' && p[3] <= '9' &&
        (MIME_HAS_(b, 4u, "1AY&SY") || MIME_HAS_(b, 4u, "\x17\x72\x45\x38\x50\x90"))) return MIME_(bzip2);     /* the second: empty */
    /* Two letters are not enough: also four bytes that are 0, and the size of the next header, which has few values. */
    if (MIME_HAS_(b, 0u, "BM") && MIME_HAS_(b, 6u, "\0\0\0") && MIME_HAS_(b, 15u, "\0\0\0") && p[9] == 0u && p[14] != 0u &&
        memchr("\x0C\x28\x34\x38\x40\x6C\x7C", p[14], 7u) != NULL) return MIME_(bmp);
    return 0u;
}

/* 0: unknown. `*open`: what the name can say better. */
static uint16_t mime_sniff_(const MimeBytes_ *b, uint8_t *open)
{
    *open = MIME_EXACT_;
    if (MIME_HAS_(b, 0u, "%PDF-")) return MIME_(pdf);
    if (!mime_is_text_(b)) return mime_binary_(b, open);
    {
        const size_t at = MIME_HAS_(b, 0u, "\xEF\xBB\xBF") ? 3u : 0u;
        if (MIME_HAS_(b, at, "WEBVTT") && (b->size == at + 6u || memchr(" \t\r\n", b->p[at + 6u], 4u) != NULL)) return MIME_(vtt);
    }
    *open = MIME_IN_TEXT_;
    return MIME_(text);
}

/* Headers of a few bits that also other data can have by chance. */
static bool mime_is_weak_(const MimeBytes_ *b, unsigned open)
{
    const unsigned char *const p = b->p;
    if (open == MIME_WEAK_MOV_) {       /* before there was "ftyp" */
        uint32_t atom_size;
        if (b->size < 8u || mime_is_text_(b)) return false;
        atom_size = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
        if (MIME_HAS_(b, 4u, "wide")) return atom_size == 8u;
        if (atom_size != 0u && atom_size != 1u && atom_size < 8u) return false;
        return MIME_HAS_(b, 4u, "moov") || MIME_HAS_(b, 4u, "mdat") || MIME_HAS_(b, 4u, "free") || MIME_HAS_(b, 4u, "skip");
    }
    if (b->size < 3u || p[0] != 0xFFu) return false;
    if (open == MIME_WEAK_MP3_) return (p[1] & 0xE6u) == 0xE2u && (p[1] & 0x18u) != 0x08u && (p[2] & 0xF0u) != 0xF0u && (p[2] & 0x0Cu) != 0x0Cu;
    return open == MIME_WEAK_AAC_ && (p[1] & 0xF6u) == 0xF0u && (p[2] & 0x3Cu) < 13u << 2;
}

static MimeBytes_ mime_bytes_(const void *data, size_t size)
{
    MimeBytes_ b;
    b.p = (const unsigned char *)data;
    b.size = data == NULL ? 0u : size < LNV_MIME_SNIFF_BYTES ? size : LNV_MIME_SNIFF_BYTES;
    return b;
}

const char *lnv_mime_from_data(const void *data, size_t size)
{
    const MimeBytes_ b = mime_bytes_(data, size);
    uint8_t open;
    return b.size > 0u ? mime_text_(mime_sniff_(&b, &open)) : NULL;
}

const char *lnv_mime_detect(LnvStr name, const void *data, size_t size)
{
    const MimeBytes_ b = mime_bytes_(data, size);
    const MimeExtension_ *const e = mime_by_name_(name);
    uint16_t type;
    uint8_t open;
    if (b.size == 0u || (e != NULL && mime_is_weak_(&b, e->open))) return e != NULL ? mime_text_(e->type) : NULL;
    type = mime_sniff_(&b, &open);
    if (e != NULL && open != MIME_EXACT_ && (e->open == open || (open == MIME_IN_ID3_ && (e->open == MIME_IS_FLAC_ || e->open == MIME_WEAK_AAC_)))) type = e->type;
    return mime_text_(type);
}
