/*
 * Lunivect Core - tests: types of files by name and by contents (RFC-0039 section 7).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

#include "lunivect/core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* mime_table.c: whether the tables are sorted, without doubles, and lead to names of types. */
const char *mime_table_problem(void);
unsigned mime_table_extensions(void);

#define DOCX "application/vnd.openxmlformats-officedocument.wordprocessingml.document"
#define XLSX "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet"
#define PPTX "application/vnd.openxmlformats-officedocument.presentationml.presentation"
#define ODF  "application/vnd.oasis.opendocument."

typedef struct MimeName { const char *extension, *type; } MimeName;
static const MimeName mm_names[] = {
    /* what Lunivect reads */
    {"png", "image/png"}, {"jpg", "image/jpeg"}, {"jpeg", "image/jpeg"}, {"jfif", "image/jpeg"},
    {"wav", "audio/vnd.wave"}, {"flac", "audio/flac"}, {"mp3", "audio/mpeg"}, {"ogg", "audio/ogg"}, {"oga", "audio/ogg"},
    {"opus", "audio/ogg"}, {"ogv", "video/ogg"}, {"aac", "audio/aac"}, {"mp4", "video/mp4"}, {"m4v", "video/mp4"},
    {"m4a", "audio/mp4"}, {"m4b", "audio/mp4"}, {"ivf", "video/x-ivf"}, {"srt", "application/x-subrip"}, {"vtt", "text/vtt"},
    {"ttf", "font/ttf"}, {"otf", "font/otf"}, {"ttc", "font/collection"},
    {"gltf", "model/gltf+json"}, {"glb", "model/gltf-binary"}, {"obj", "model/obj"}, {"mtl", "model/mtl"},
    /* pictures, sound, video and fonts of others */
    {"gif", "image/gif"}, {"webp", "image/webp"}, {"bmp", "image/bmp"}, {"ico", "image/vnd.microsoft.icon"}, {"tif", "image/tiff"},
    {"tiff", "image/tiff"}, {"avif", "image/avif"}, {"heic", "image/heic"}, {"heif", "image/heif"}, {"svg", "image/svg+xml"},
    {"mov", "video/quicktime"}, {"mkv", "video/matroska"}, {"mka", "audio/matroska"}, {"webm", "video/webm"}, {"avi", "video/vnd.avi"},
    {"woff", "font/woff"}, {"woff2", "font/woff2"},
    /* archives and documents */
    {"zip", "application/zip"}, {"7z", "application/x-7z-compressed"}, {"rar", "application/vnd.rar"}, {"gz", "application/gzip"},
    {"tgz", "application/gzip"}, {"xz", "application/x-xz"}, {"bz2", "application/x-bzip2"}, {"zst", "application/zstd"},
    {"tar", "application/x-tar"}, {"pdf", "application/pdf"}, {"docx", DOCX}, {"xlsx", XLSX}, {"pptx", PPTX},
    {"doc", "application/msword"}, {"xls", "application/vnd.ms-excel"}, {"ppt", "application/vnd.ms-powerpoint"},
    {"odt", ODF "text"}, {"ods", ODF "spreadsheet"}, {"odp", ODF "presentation"}, {"epub", "application/epub+zip"},
    /* text */
    {"txt", "text/plain"}, {"log", "text/plain"}, {"md", "text/markdown"}, {"csv", "text/csv"}, {"json", "application/json"},
    {"xml", "application/xml"}, {"html", "text/html"}, {"htm", "text/html"}, {"css", "text/css"}, {"js", "text/javascript"},
    {"mjs", "text/javascript"}, {"yaml", "application/yaml"}, {"yml", "application/yaml"}};

static bool mm_is(const char *a, const char *b) { return a == NULL || b == NULL ? a == b : strcmp(a, b) == 0; }

/* The data in a block of exactly this size, so that ASan sees a read behind it. */
static const char *mm_exact(const char *name, const void *data, size_t size)
{
    void *const copy = malloc(size > 0u ? size : 1u);
    const char *type;
    if (copy == NULL) {
        lnv_test_failf(__FILE__, __LINE__, "out of memory");
        return NULL;
    }
    if (size > 0u) memcpy(copy, data, size);
    type = name == NULL ? lnv_mime_from_data(copy, size) : lnv_mime_detect(lnv_str_from_cstr(name), copy, size);
    free(copy);
    return type;
}

static void mm_expect_at(int line, const char *name, const void *data, size_t size, const char *want)
{
    const char *const type = mm_exact(name, data, size);
    if (!mm_is(type, want)) {
        lnv_test_failf(__FILE__, line, "\"%s\", %u bytes: %s, not %s", name != NULL ? name : "", (unsigned)size, type != NULL ? type : "NULL", want != NULL ? want : "NULL");
    }
}
#define MM_DATA(name, text, want) mm_expect_at(__LINE__, name, text, sizeof(text) - 1u, want)

/* ==== By name ========================================================================= */

static void test_names(void)
{
    size_t i;
    LNV_CHECK(mime_table_problem() == NULL);
    if (mime_table_problem() != NULL) printf("  %s\n", mime_table_problem());
    LNV_CHECK_EQ_U64(mime_table_extensions(), LNV_ARRAY_COUNT(mm_names));
    for (i = 0u; i < LNV_ARRAY_COUNT(mm_names); ++i) {
        char name[32], upper[32];
        const char *const e = mm_names[i].extension;
        size_t k;
        (void)snprintf(name, sizeof(name), "dir.x/a.b.%s", e);
        memcpy(upper, name, sizeof(upper));
        for (k = 8u; upper[k] != '\0'; ++k) {
            if (upper[k] >= 'a' && upper[k] <= 'z' && k % 2u == 0u) upper[k] = (char)(upper[k] - 32);
        }
        if (!mm_is(lnv_mime_from_name(lnv_str_from_cstr(name)), mm_names[i].type) || !mm_is(lnv_mime_from_name(lnv_str_from_cstr(upper)), mm_names[i].type)) {
            lnv_test_failf(__FILE__, __LINE__, "%s, %s: not %s", name, upper, mm_names[i].type);
        }
        /* Nothing that is a little longer or shorter, unless that is another one. */
        for (k = 0u; k < 2u; ++k) {
            const char *type;
            size_t j;
            (void)snprintf(name, sizeof(name), "a.%s%s", e, k == 0u ? "x" : "");
            if (k == 1u) name[strlen(name) - 1u] = '\0';
            type = lnv_mime_from_name(lnv_str_from_cstr(name));
            for (j = 0u; j < LNV_ARRAY_COUNT(mm_names) && strcmp(name + 2, mm_names[j].extension) != 0; ++j) {}
            if (!mm_is(type, j < LNV_ARRAY_COUNT(mm_names) ? mm_names[j].type : NULL)) lnv_test_failf(__FILE__, __LINE__, "%s: %s", name, type != NULL ? type : "NULL");
        }
    }
    {
        static const char *const none[] = {"", "a", ".png", "a.", "png", "a.png/", "a.png/b", "a.png.", "a.p ng", "a.\xE5\x9B\xBE", "a.pngpngpngpng", "a.webmanifest", "a.\x01", "a.@", "a.zzzzz", "a.0"};
        for (i = 0u; i < LNV_ARRAY_COUNT(none); ++i) {
            const char *const want = strcmp(none[i], "a.png/") == 0 ? "image/png" : NULL;    /* '/' at the end does not count */
            if (!mm_is(lnv_mime_from_name(lnv_str_from_cstr(none[i])), want)) lnv_test_failf(__FILE__, __LINE__, "\"%s\"", none[i]);
        }
        /* '`' is '@' with the bit that makes letters small. */
        LNV_CHECK(lnv_mime_from_name(LNV_STR("a.\x10\x4E\x47")) == NULL);
    }
    /* Not everything behind the name is read, and there may be no NUL. */
    LNV_CHECK(mm_is(lnv_mime_from_name(lnv_str_make("a.jpgx", 5u)), "image/jpeg") && lnv_mime_from_name(lnv_str_make(NULL, 0u)) == NULL);
    /* KI-2104: trailing NUL byte inside the extension must not match zero-padded table entries. */
    LNV_CHECK(lnv_mime_from_name(lnv_str_make("a.7z\0", 5u)) == NULL);
    LNV_CHECK(lnv_mime_from_name(lnv_str_make("a.png\0", 6u)) == NULL);
#if defined(_WIN32)
    LNV_CHECK(mm_is(lnv_mime_from_name(LNV_STR("C:\\a.png\\b.MP3")), "audio/mpeg") && lnv_mime_from_name(LNV_STR("a.txt:b.png")) == NULL);
#else
    LNV_CHECK(mm_is(lnv_mime_from_name(LNV_STR("a:b.png")), "image/png"));
#endif
}

/* ==== By contents ===================================================================== */

typedef struct MimeData {
    const char *bytes;
    size_t size;            /* so many are needed; behind them the test puts zeros */
    const char *type;       /* of the contents alone */
    const char *extension;  /* a name that fits, and what both together give */
    const char *both;
} MimeData;
#define MM_BYTES(text) text, sizeof(text) - 1u

#define EBML "\x1A\x45\xDF\xA3\x9F\x42\x86\x81\x01\x42\xF7\x81\x01\x42\xF2\x81\x04\x42\xF3\x81\x08\x42\x82"
#define OGG_PAGE "OggS\0\2\0\0\0\0\0\0\0\0\1\2\3\4\0\0\0\0\1\2\3\4\1\x2A"
#define ZIP_MIMETYPE "PK\3\4\x14\0\0\0\0\0\0\0\0\0\1\2\3\4\x14\0\0\0\x14\0\0\0\x08\0\0\0mimetype"
#define BMP_HEADER "BM\x46\0\0\0\0\0\0\0\x36\0\0\0"

static const MimeData mm_data[] = {
    {MM_BYTES("\x89PNG\r\n\x1A\n"), "image/png", "png", "image/png"},
    {MM_BYTES("\xFF\xD8\xFF"), "image/jpeg", "jpg", "image/jpeg"},
    {MM_BYTES("GIF87a"), "image/gif", "gif", "image/gif"},
    {MM_BYTES("GIF89a"), "image/gif", "gif", "image/gif"},
    {MM_BYTES("RIFF\x24\0\0\0WEBP"), "image/webp", "webp", "image/webp"},
    {MM_BYTES(BMP_HEADER "\x28\0\0\0"), "image/bmp", "bmp", "image/bmp"},
    {MM_BYTES(BMP_HEADER "\x0C\0\0\0"), "image/bmp", "bmp", "image/bmp"},
    {MM_BYTES(BMP_HEADER "\x7C\0\0\0"), "image/bmp", "bmp", "image/bmp"},
    {MM_BYTES("\0\0\1\0"), "image/vnd.microsoft.icon", "ico", "image/vnd.microsoft.icon"},
    {MM_BYTES("II*\0"), "image/tiff", "tif", "image/tiff"},
    {MM_BYTES("MM\0*"), "image/tiff", "tiff", "image/tiff"},
    {MM_BYTES("II+\0"), "image/tiff", "tif", "image/tiff"},
    {MM_BYTES("MM\0+"), "image/tiff", "tif", "image/tiff"},
    {MM_BYTES("\0\0\0\x18" "ftypavif"), "image/avif", "avif", "image/avif"},
    {MM_BYTES("\0\0\0\x18" "ftypavis"), "image/avif", "avif", "image/avif"},
    {MM_BYTES("\0\0\0\x18" "ftypmif1\0\0\0\0mif1avif"), "image/avif", "avif", "image/avif"},
    {MM_BYTES("\0\0\0\x18" "ftypheic"), "image/heic", "heic", "image/heic"},
    {MM_BYTES("\0\0\0\x18" "ftypheix"), "image/heic", "heic", "image/heic"},
    {MM_BYTES("\0\0\0\x18" "ftypmif1\0\0\0\0mif1heic"), "image/heic", "heif", "image/heic"},
    {MM_BYTES("\0\0\0\x14" "ftypmif1\0\0\0\0mif1"), "image/heif", "heif", "image/heif"},
    {MM_BYTES("\0\0\0\x14" "ftypmsf1\0\0\0\0msf1"), "image/heif", "heif", "image/heif"},
    {MM_BYTES("RIFF\x24\0\0\0WAVE"), "audio/vnd.wave", "wav", "audio/vnd.wave"},
    {MM_BYTES("RF64\xFF\xFF\xFF\xFFWAVE"), "audio/vnd.wave", "wav", "audio/vnd.wave"},
    {MM_BYTES("RIFX\0\0\0\x24WAVE"), "audio/vnd.wave", "wav", "audio/vnd.wave"},
    {MM_BYTES("fLaC\0\0\0\x22"), "audio/flac", "flac", "audio/flac"},
    {MM_BYTES("ID3\4\0\0\0\0\0\1"), "audio/mpeg", "mp3", "audio/mpeg"},
    {MM_BYTES("ID3\4\0\0\0\0\0\1"), "audio/mpeg", "aac", "audio/aac"},      /* the tag can be in front of these, too */
    {MM_BYTES("ID3\3\0\0\0\0\0\1"), "audio/mpeg", "flac", "audio/flac"},
    {MM_BYTES("ID3\3\0\0\0\0\0\1"), "audio/mpeg", "wav", "audio/mpeg"},
    {MM_BYTES("\xFF\xFB\x90\x64"), NULL, "mp3", "audio/mpeg"},
    {MM_BYTES("\xFF\xF3\x40\xC4"), NULL, "mp3", "audio/mpeg"},
    {MM_BYTES("\xFF\xE2\x40\xC4"), NULL, "mp3", "audio/mpeg"},             /* MPEG 2.5 */
    {MM_BYTES("\xFF\xF1\x50\x80"), NULL, "aac", "audio/aac"},
    {MM_BYTES("\xFF\xF8\x50\x80"), NULL, "aac", "audio/aac"},
    {MM_BYTES(OGG_PAGE "\1vorbis"), "audio/ogg", "ogg", "audio/ogg"},
    {MM_BYTES(OGG_PAGE "OpusHead"), "audio/ogg", "opus", "audio/ogg"},
    {MM_BYTES(OGG_PAGE "\x80theora"), "video/ogg", "ogg", "video/ogg"},
    {MM_BYTES(OGG_PAGE "fishead\0"), "audio/ogg", "ogv", "video/ogg"},      /* says what is in the file only later */
    {MM_BYTES("\0\0\0\x18" "ftypmp42\0\0\0\0isom"), "video/mp4", "mp4", "video/mp4"},
    {MM_BYTES("\0\0\0\x18" "ftypisom\0\0\0\0mp42"), "video/mp4", "m4a", "audio/mp4"},
    {MM_BYTES("\0\0\0\x18" "ftypM4A \0\0\0\0mp42"), "audio/mp4", "m4a", "audio/mp4"},
    {MM_BYTES("\0\0\0\x18" "ftypM4A \0\0\0\0mp42"), "audio/mp4", "mp4", "audio/mp4"},
    {MM_BYTES("\0\0\0\x18" "ftypM4B \0\0\0\0mp42"), "audio/mp4", "m4b", "audio/mp4"},
    {MM_BYTES("\0\0\0\x14" "ftypqt  \0\0\0\0qt  "), "video/quicktime", "mov", "video/quicktime"},
    {MM_BYTES("\0\0\0\x14" "ftypqt  \0\0\0\0qt  "), "video/quicktime", "mp4", "video/quicktime"},
    {MM_BYTES("\0\0\0\x18" "ftypcrx \0\0\0\1crx isom"), NULL, "mp4", NULL},   /* a photo of a Canon camera */
    {MM_BYTES("\0\0\0\x08wide"), NULL, "mov", "video/quicktime"},           /* before there was "ftyp" */
    {MM_BYTES("\0\0\x10\0moov"), NULL, "mov", "video/quicktime"},
    {MM_BYTES("\0\0\x10\0mdat"), NULL, "mov", "video/quicktime"},
    {MM_BYTES("\0\0\x10\0free"), NULL, "mov", "video/quicktime"},
    {MM_BYTES("\0\0\x10\0skip"), NULL, "mov", "video/quicktime"},
    {MM_BYTES("\0\0\x10\0moof"), NULL, "mov", NULL},
    {MM_BYTES("DKIF\0\0\x20\0"), "video/x-ivf", "ivf", "video/x-ivf"},
    {MM_BYTES(EBML "\x84webm"), "video/webm", "webm", "video/webm"},
    {MM_BYTES(EBML "\x88matroska"), "video/matroska", "mkv", "video/matroska"},
    {MM_BYTES(EBML "\x88matroska"), "video/matroska", "mka", "audio/matroska"},
    {MM_BYTES(EBML "\x84webm"), "video/webm", "mkv", "video/webm"},
    {MM_BYTES("RIFF\x24\0\0\0AVI "), "video/vnd.avi", "avi", "video/vnd.avi"},
    {MM_BYTES("\0\1\0\0\0\x12"), "font/ttf", "ttf", "font/ttf"},
    {MM_BYTES("OTTO\0\x0C"), "font/otf", "otf", "font/otf"},
    {MM_BYTES("ttcf\0\1\0\0"), "font/collection", "ttc", "font/collection"},
    {MM_BYTES("wOFF\0\1\0\0"), "font/woff", "woff", "font/woff"},
    {MM_BYTES("wOF2\0\1\0\0"), "font/woff2", "woff2", "font/woff2"},
    {MM_BYTES("glTF\2\0\0\0"), "model/gltf-binary", "glb", "model/gltf-binary"},
    {MM_BYTES("PK\3\4\x14\0"), "application/zip", "zip", "application/zip"},
    {MM_BYTES("PK\5\6\0\0"), "application/zip", "zip", "application/zip"},
    {MM_BYTES("PK\3\4\x14\0"), "application/zip", "docx", DOCX},
    {MM_BYTES("PK\3\4\x14\0"), "application/zip", "xlsx", XLSX},
    {MM_BYTES("PK\3\4\x14\0"), "application/zip", "pptx", PPTX},
    {MM_BYTES("PK\3\4\x14\0"), "application/zip", "odt", ODF "text"},
    {MM_BYTES("PK\3\4\x14\0"), "application/zip", "ods", ODF "spreadsheet"},
    {MM_BYTES("PK\3\4\x14\0"), "application/zip", "odp", ODF "presentation"},
    {MM_BYTES("PK\3\4\x14\0"), "application/zip", "epub", "application/epub+zip"},
    {MM_BYTES(ZIP_MIMETYPE "application/epub+zipPK\3\4"), "application/epub+zip", "zip", "application/epub+zip"},
    {MM_BYTES("PK\3\4\x14\0\0\0\0\0\0\0\0\0\1\2\3\4\x14\0\0\0\x14\0\0\0\x08\0\0\0type.txt" "application/epub+zipPK\3\4"), "application/zip", "zip", "application/zip"},
    {MM_BYTES(ZIP_MIMETYPE ODF "textPK\3\4"), ODF "text", "odt", ODF "text"},
    {MM_BYTES(ZIP_MIMETYPE ODF "spreadsheetPK\3\4"), ODF "spreadsheet", "docx", ODF "spreadsheet"},
    {MM_BYTES(ZIP_MIMETYPE ODF "presentationPK\3\4"), ODF "presentation", "odp", ODF "presentation"},
    {MM_BYTES(ZIP_MIMETYPE ODF "text-templatePK\3\4"), "application/zip", "zip", "application/zip"},
    {MM_BYTES("7z\xBC\xAF\x27\x1C\0\4"), "application/x-7z-compressed", "7z", "application/x-7z-compressed"},
    {MM_BYTES("Rar!\x1A\7\0"), "application/vnd.rar", "rar", "application/vnd.rar"},
    {MM_BYTES("Rar!\x1A\7\1\0"), "application/vnd.rar", "rar", "application/vnd.rar"},
    {MM_BYTES("\x1F\x8B\x08"), "application/gzip", "gz", "application/gzip"},
    {MM_BYTES("\xFD" "7zXZ\0"), "application/x-xz", "xz", "application/x-xz"},
    {MM_BYTES("BZh91AY&SY"), "application/x-bzip2", "bz2", "application/x-bzip2"},
    {MM_BYTES("BZh1\x17\x72\x45\x38\x50\x90"), "application/x-bzip2", "bz2", "application/x-bzip2"},
    {MM_BYTES("\x28\xB5\x2F\xFD"), "application/zstd", "zst", "application/zstd"},
    {MM_BYTES("%PDF-1.7\n%\xE2\xE3\xCF\xD3\n"), "application/pdf", "pdf", "application/pdf"},
    {MM_BYTES("\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1"), "application/x-ole-storage", "doc", "application/msword"},
    {MM_BYTES("\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1"), "application/x-ole-storage", "xls", "application/vnd.ms-excel"},
    {MM_BYTES("\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1"), "application/x-ole-storage", "ppt", "application/vnd.ms-powerpoint"},
    {MM_BYTES("\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1"), "application/x-ole-storage", "docx", "application/x-ole-storage"}};

static void test_data(void)
{
    unsigned char block[LNV_MIME_SNIFF_BYTES + 64u];
    char name[32];
    size_t i, n;
    for (i = 0u; i < LNV_ARRAY_COUNT(mm_data); ++i) {
        const MimeData *const d = &mm_data[i];
        LNV_REQUIRE(d->size <= LNV_MIME_SNIFF_BYTES);
        memset(block, 0, sizeof(block));
        memcpy(block, d->bytes, d->size);
        (void)snprintf(name, sizeof(name), "a.%s", d->extension);
        mm_expect_at(__LINE__, NULL, block, sizeof(block), d->type);
        mm_expect_at(__LINE__, name, block, sizeof(block), d->both);
        mm_expect_at(__LINE__, NULL, block, LNV_MIME_SNIFF_BYTES, d->type);
        /* As long as the example, and then ever shorter: nothing is read behind the end. */
        mm_expect_at(__LINE__, name, block, d->size + 1u, d->both);
        for (n = 0u; n <= d->size; ++n) {
            const char *const type = mm_exact(NULL, block, n), *const both = mm_exact(name, block, n);
            LNV_CHECK(n > 0u ? type == NULL || strchr(type, '/') != NULL : type == NULL);
            LNV_CHECK(n > 0u ? both == NULL || strchr(both, '/') != NULL : mm_is(both, lnv_mime_from_name(lnv_str_from_cstr(name))));
        }
        for (n = d->size; n <= LNV_MIME_SNIFF_BYTES; ++n) (void)mm_exact(name, block, n);
    }
    /* A tar file says it late, and an old one not at all. */
    memset(block, 0, sizeof(block));
    memcpy(block, "folder/a.txt", 12u);
    mm_expect_at(__LINE__, "a.tar", block, sizeof(block), NULL);
    memcpy(block + 257, "ustar\0" "00", 8u);
    mm_expect_at(__LINE__, NULL, block, sizeof(block), "application/x-tar");
    mm_expect_at(__LINE__, "a.tar", block, 262u, "application/x-tar");
    mm_expect_at(__LINE__, "a.tar", block, 261u, NULL);
    LNV_CHECK(lnv_mime_from_data(NULL, 0u) == NULL && lnv_mime_from_data(NULL, 5u) == NULL && lnv_mime_from_data("", 0u) == NULL);
    LNV_CHECK(mm_is(lnv_mime_detect(LNV_STR("a.png"), NULL, 0u), "image/png") && lnv_mime_detect(LNV_STR("a"), NULL, 0u) == NULL);
    LNV_CHECK(mm_is(lnv_mime_detect(lnv_str_make(NULL, 0u), "\x1F\x8B\x08", 3u), "application/gzip"));
}

/* What is nearly one of them. */
static void test_nearly(void)
{
    MM_DATA(NULL, "\x89PNG\r\n\x1A", NULL);
    MM_DATA(NULL, "\xFF\xD8\0", NULL);
    MM_DATA(NULL, "RIFF\x24\0\0\0XXXX", NULL);
    MM_DATA(NULL, "RIF\0\x24\0\0\0WAVE", NULL);
    MM_DATA(NULL, "RF64\xFF\xFF\xFF\xFFWEBP\0", NULL);
    MM_DATA(NULL, BMP_HEADER "\x29\0\0\0", NULL);
    MM_DATA(NULL, BMP_HEADER "\x28\0\0\1", NULL);
    MM_DATA(NULL, "BM\x46\0\0\0\1\0\0\0\x36\0\0\0\x28\0\0\0", NULL);
    MM_DATA(NULL, "BX\x46\0\0\0\0\0\0\0\x36\0\0\0\x28\0\0\0", NULL);
    MM_DATA(NULL, "BZh01AY&SY\0", NULL);
    MM_DATA(NULL, "BZh:1AY&SY\0", NULL);
    MM_DATA(NULL, "BZh91AY&SX\0", NULL);
    MM_DATA(NULL, "\0\0\0\x18" "ftyp", NULL);                       /* cut off in front of what it is */
    MM_DATA(NULL, "\0\0\0\x18" "ftypmp4", NULL);
    MM_DATA(NULL, "\0\0\0\x10" "ftypmif1\0\0\0\0avif", "image/heif");   /* behind the end of the list */
    MM_DATA(NULL, "\0\0\0\x18" "ftypmif1avifmif1", "image/heif");       /* that is the version, not a name */
    MM_DATA(NULL, "\1\0\0\x18" "ftypmif1\0\0\0\0mif1avif", "image/avif");
    MM_DATA(NULL, "\0\0\0\0" "ftypheic\0\0\0\0", "image/heic");         /* the first name counts, whatever the size is */
    MM_DATA(NULL, "\x1A\x45\xDF\xA3", "video/matroska");
    MM_DATA(NULL, EBML "\x84web", "video/matroska");
    MM_DATA(NULL, "\x1A\x45\xDF\xA3webm", "video/matroska");
    MM_DATA(NULL, "ID3\4", "audio/mpeg");
    MM_DATA(NULL, "ID3\xFF\0", NULL);
    /* Weak ones: the name is right, but the rest of the header is not. */
    MM_DATA("a.mp3", "\xFF\xFB\xF0\1", NULL);
    MM_DATA("a.mp3", "\xFF\xFB\x9C\1", NULL);
    MM_DATA("a.mp3", "\xFF\xEB\x90\1", NULL);
    MM_DATA("a.mp3", "\xFF\xFD\x90\1", NULL);
    MM_DATA("a.mp3", "\xFF\xF1\x50\1", NULL);
    MM_DATA("a.mp3", "\xFE\xFB\x90\1", NULL);
    MM_DATA("a.mp3", "\xFF\xFB", "text/plain");                      /* too short to say more */
    MM_DATA("a.aac", "\xFF\xFB\x90\1", NULL);
    MM_DATA("a.aac", "\xFF\xF1\x7C\1", NULL);
    MM_DATA("a.aac", "\xFF\xE1\x50\1", NULL);
    MM_DATA("a.wav", "\xFF\xFB\x90\1", NULL);
    MM_DATA("a.mp4", "\0\0\0\x08wide", NULL);
    MM_DATA("a.mov", "\0\0\0\x08wid", NULL);
    /* KI-2104: plain text or impossible QuickTime atom sizes must not sniff as video/quicktime. */
    MM_DATA("a.mov", "The free world", "text/plain");
    MM_DATA("a.mov", "1234skipping", "text/plain");
    MM_DATA("a.mov", "1234wide text", "text/plain");
    MM_DATA("a.mov", "1234moov text", "text/plain");
    MM_DATA("a.mov", "1234mdat text", "text/plain");
    MM_DATA("a.mov", "\0\0\0\x05" "free", NULL);
    MM_DATA("a.mov", "\0\0\0\x10wide", NULL);
    MM_DATA("a.mov", "\0\0\0\0mdat", "video/quicktime");
    MM_DATA("a.mov", "\0\0\0\1mdat\0\0\0\0\0\0\x10\0", "video/quicktime");
    MM_DATA(NULL, "\xD0\xCF\x11\xE0\xA1\xB1\x1A", NULL);
}

static void test_text(void)
{
    static const char *const kinds[] = {"txt", "log", "md", "csv", "json", "xml", "html", "htm", "css", "js", "mjs", "yaml", "yml", "svg", "srt", "gltf", "obj", "mtl", "vtt"};
    char text[LNV_MIME_SNIFF_BYTES + 8u], name[16];
    size_t i;
    int c;
    /* Control characters that text does not have (WHATWG MIME Sniffing, "binary data byte"). */
    for (c = 0; c < 256; ++c) {
        const bool binary = c <= 8 || c == 0x0B || (c >= 0x0E && c <= 0x1A) || (c >= 0x1C && c <= 0x1F);
        memset(text, 'a', sizeof(text));
        text[LNV_MIME_SNIFF_BYTES - 1u] = (char)c;
        mm_expect_at(__LINE__, NULL, text, sizeof(text), binary ? NULL : "text/plain");
        text[LNV_MIME_SNIFF_BYTES - 1u] = 'a';
        text[LNV_MIME_SNIFF_BYTES] = (char)c;           /* not looked at */
        mm_expect_at(__LINE__, NULL, text, sizeof(text), "text/plain");
        text[0] = (char)c;
        mm_expect_at(__LINE__, NULL, text, 1u, binary ? NULL : "text/plain");
    }
    for (i = 0u; i < LNV_ARRAY_COUNT(kinds); ++i) {
        const char *want;
        (void)snprintf(name, sizeof(name), "a.%s", kinds[i]);
        want = lnv_mime_from_name(lnv_str_from_cstr(name));
        LNV_CHECK(want != NULL);
        MM_DATA(name, "<a>1", want);
        MM_DATA(name, "\xEF\xBB\xBF{}", want);
        MM_DATA(name, "\xFF\xFE{\0}\0", want);
        MM_DATA(name, "\x89PNG\r\n\x1A\n", "image/png");
        MM_DATA(name, "a\0b", NULL);
    }
    MM_DATA(NULL, "<!DOCTYPE html><html>", "text/plain");
    MM_DATA(NULL, "<?xml version=\"1.0\"?><svg/>", "text/plain");
    MM_DATA(NULL, "[00:01.00]\xC4\xE3\xBA\xC3\r\n", "text/plain");     /* GBK */
    MM_DATA(NULL, "\xFE\xFF\0a", "text/plain");
    MM_DATA(NULL, "\xFF\xFE" "a\0", "text/plain");
    MM_DATA(NULL, "\xEF\xBB\xBF\1", "text/plain");
    MM_DATA(NULL, "\xEF\xBB\1", NULL);
    MM_DATA("a.png", "hello", "text/plain");
    MM_DATA("a.docx", "hello", "text/plain");
    MM_DATA("a.xyz", "hello", "text/plain");
    MM_DATA("a.mp3", "hello", "text/plain");
    /* Words, not the headers that begin with the same letters. */
    MM_DATA(NULL, "BMW and others", "text/plain");
    MM_DATA(NULL, "ID3 tags", "text/plain");
    MM_DATA(NULL, "OTTO and others", "text/plain");
    MM_DATA(NULL, "GIF89a is a format", "text/plain");
    MM_DATA(NULL, "RIFFs, WAVE and others", "text/plain");
    MM_DATA(NULL, "1234ftypmp42", "text/plain");
    /* Subtitles say what they are. */
    MM_DATA(NULL, "WEBVTT", "text/vtt");
    MM_DATA(NULL, "WEBVTT\n\n", "text/vtt");
    MM_DATA(NULL, "WEBVTT\r\n", "text/vtt");
    MM_DATA(NULL, "WEBVTT - a title", "text/vtt");
    MM_DATA(NULL, "WEBVTT\ta", "text/vtt");
    MM_DATA(NULL, "\xEF\xBB\xBFWEBVTT\n", "text/vtt");
    MM_DATA("a.srt", "WEBVTT\n", "text/vtt");
    MM_DATA(NULL, "WEBVTTX", "text/plain");
    MM_DATA(NULL, "WEBVT", "text/plain");
    MM_DATA(NULL, "\xFF\xFEW", "text/plain");
    /* PDF can have nothing but text at the start. */
    MM_DATA(NULL, "%PDF-1.4\n1 0 obj", "application/pdf");
    MM_DATA(NULL, "%PDF-1.4\n\1", "application/pdf");
    MM_DATA(NULL, "%PDF 1.4", "text/plain");
}

/* ==== The files of this repository ==================================================== */

/* What the other modules of Lunivect can read is known here, too: the samples of their tests. */
static void test_samples(void)
{
#if defined(LNV_MIME_SAMPLES_DIR)
    static const struct { const char *name, *data, *both; } files[] = {
        {"tests/image/data/gray8.png", "image/png", "image/png"}, {"tests/image/data/gray16.png", "image/png", "image/png"},
        {"tests/image/data/interlaced_rgba8.png", "image/png", "image/png"}, {"tests/image/data/palette_trns.png", "image/png", "image/png"},
        {"tests/image/data/gray.jpg", "image/jpeg", "image/jpeg"}, {"tests/image/data/progressive.jpg", "image/jpeg", "image/jpeg"},
        {"tests/image/data/q90_444.jpg", "image/jpeg", "image/jpeg"}, {"tests/image/data/not_an_image.bin", "text/plain", "text/plain"},
        {"tests/media/fixtures/av1_aac_numbered.mp4", "video/mp4", "video/mp4"}, {"tests/media/fixtures/av1_bt601_8bit_gop15.mp4", "video/mp4", "video/mp4"},
        {"tests/media/fixtures/av1_bt709_8bit_gop15.ivf", "video/x-ivf", "video/x-ivf"}, {"tests/media/fixtures/av1_bt709_10bit_gop15.ivf", "video/x-ivf", "video/x-ivf"},
        {"tests/media/fixtures/chirp_aac_44100.m4a", "audio/mp4", "audio/mp4"}, {"tests/media/fixtures/chirp_alac_44100.m4a", "audio/mp4", "audio/mp4"},
        {"tests/media/fixtures/chirp_heaac_44100.m4a", "audio/mp4", "audio/mp4"}, {"tests/media/fixtures/chirp_mp3_44100.mp3", NULL, "audio/mpeg"},
        {"tests/media/fixtures/ogg_vorbis_chained_2ch_then_1ch.ogg", "audio/ogg", "audio/ogg"},
        {"tests/fuzz/corpus/media_subtitle/sample.srt", "text/plain", "application/x-subrip"},
        {"tests/fuzz/corpus/clipboard_bmp/01_valid_24bpp_odd_stride.bmp", "image/bmp", "image/bmp"},
        {"tests/fuzz/corpus/clipboard_bmp/04_valid_32bpp_v5_bitfields.bmp", "image/bmp", "image/bmp"},
        {"tests/fuzz/corpus/clipboard_bmp/05_valid_32bpp_v4_bitfields_topdown.bmp", "image/bmp", "image/bmp"},
        {"tests/fuzz/corpus/font/minimal_square.ttf", "font/ttf", "font/ttf"},
        {"third_party/ibm-plex-sans/packages/plex-sans/fonts/complete/ttf/IBMPlexSans-Regular.ttf", "font/ttf", "font/ttf"},
        {"tests/fuzz/corpus/gltf/minimal_tri.gltf", "text/plain", "model/gltf+json"}, {"tests/fuzz/corpus/obj/minimal_tri.obj", "text/plain", "model/obj"},
        {"assets/branding/logo.svg", "text/plain", "image/svg+xml"}, {"README.md", "text/plain", "text/markdown"},
        {"CMakePresets.json", "text/plain", "application/json"}};
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(files); ++i) {
        char path[1024];
        void *data = NULL;
        size_t size = 0u;
        const int n = snprintf(path, sizeof(path), "%s/%s", LNV_MIME_SAMPLES_DIR, files[i].name);
        LNV_REQUIRE(n > 0 && (size_t)n < sizeof(path));
        if (lnv_fs_read_all(lnv_native_file_system(), path, lnv_default_allocator(), (size_t)64 << 20, &data, &size) != LNV_OK) {
            lnv_test_failf(__FILE__, __LINE__, "cannot read %s", files[i].name);
            continue;
        }
        mm_expect_at(__LINE__, NULL, data, size, files[i].data);
        mm_expect_at(__LINE__, files[i].name, data, size, files[i].both);
        lnv_free(lnv_default_allocator(), data, size + 1u, 1u);
    }
#else
    printf("  SKIP: the samples are not on this device\n");
#endif
}

LNV_TEST_SUITE(mime) = {
    {"mime.names", test_names},
    {"mime.data", test_data},
    {"mime.nearly", test_nearly},
    {"mime.text", test_text},
    {"mime.samples", test_samples},
};
LNV_TEST_SUITE_COUNT(mime);
