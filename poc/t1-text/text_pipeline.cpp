/* PoC-T1: Complete 9-stage text layout & rasterization pipeline implementation.
 * Experimental PoC code -- must not be referenced or copied by src/.
 * SPDX-License-Identifier: MIT */

#include "text_pipeline.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#pragma warning(push, 0)
#include <windows.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_SFNT_NAMES_H
#include FT_TRUETYPE_IDS_H
#include <hb-ft.h>
#include <hb-ot.h>
#include <SheenBidi/SheenBidi.h>
#include <graphemebreak.h>
#include <linebreak.h>
#pragma warning(pop)

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <unordered_set>

double poc_now_us()
{
    static LARGE_INTEGER freq = []() {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return (static_cast<double>(now.QuadPart) * 1e6) / static_cast<double>(freq.QuadPart);
}

namespace {

uint32_t quantize_size_64(float size_px)
{
    float clamped = std::max(1.0f, size_px);
    return static_cast<uint32_t>(std::lround(clamped * 64.0f));
}

std::string decode_sfnt_name(const FT_SfntName &sn)
{
    if (!sn.string || sn.string_len == 0) return std::string();
    if (sn.platform_id == TT_PLATFORM_MICROSOFT &&
        (sn.encoding_id == TT_MS_ID_UNICODE_CS || sn.encoding_id == TT_MS_ID_UCS_4)) {
        /* UTF-16BE */
        std::u16string u16;
        for (size_t i = 0; i + 1 < sn.string_len; i += 2) {
            char16_t ch = static_cast<char16_t>((static_cast<uint16_t>(sn.string[i]) << 8) |
                                                static_cast<uint16_t>(sn.string[i + 1]));
            u16.push_back(ch);
        }
        int n = WideCharToMultiByte(CP_UTF8, 0, reinterpret_cast<const wchar_t *>(u16.data()),
                                    static_cast<int>(u16.size()), nullptr, 0, nullptr, nullptr);
        if (n <= 0) return std::string();
        std::string out(static_cast<size_t>(n), '\0');
        WideCharToMultiByte(CP_UTF8, 0, reinterpret_cast<const wchar_t *>(u16.data()),
                            static_cast<int>(u16.size()), out.data(), n, nullptr, nullptr);
        return out;
    }
    if (sn.platform_id == TT_PLATFORM_MACINTOSH && sn.encoding_id == TT_MAC_ID_ROMAN) {
        return std::string(reinterpret_cast<const char *>(sn.string), sn.string_len);
    }
    return std::string();
}

void extract_ft_metadata(const std::vector<uint8_t> &bytes, uint32_t face_index, FontMetadata *meta)
{
    FT_Library lib = nullptr;
    if (FT_Init_FreeType(&lib) != 0 || !lib) return;
    FT_Face face = nullptr;
    if (FT_New_Memory_Face(lib, bytes.data(), static_cast<FT_Long>(bytes.size()),
                           static_cast<FT_Long>(face_index), &face) == 0 &&
        face) {
        if (meta->family_name.empty() && face->family_name) {
            meta->family_name = face->family_name;
        }
        const char *ps = FT_Get_Postscript_Name(face);
        if (ps) meta->postscript_name = ps;

        FT_UInt count = FT_Get_Sfnt_Name_Count(face);
        for (FT_UInt i = 0; i < count; i++) {
            FT_SfntName sn{};
            if (FT_Get_Sfnt_Name(face, i, &sn) == 0 && sn.name_id == TT_NAME_ID_VERSION_STRING) {
                std::string v = decode_sfnt_name(sn);
                if (!v.empty()) {
                    meta->version_string = v;
                    if (sn.platform_id == TT_PLATFORM_MICROSOFT && sn.language_id == TT_MS_LANGID_ENGLISH_UNITED_STATES) {
                        break;
                    }
                }
            }
        }
        FT_Done_Face(face);
    }
    FT_Done_FreeType(lib);
}

struct ItemRun {
    size_t byte_start = 0;
    size_t byte_end = 0;
    uint8_t bidi_level = 0;
    hb_script_t script = HB_SCRIPT_COMMON;
    uint32_t font_id = 0;
    float font_scale = 1.0f;
};

bool is_ascii_space_or_tab(char c)
{
    return c == ' ' || c == '\t';
}

/* Split UTF-8 text into paragraphs by \r\n, \n, or U+2029 (E2 80 A9). */
std::vector<std::pair<size_t, size_t>> split_paragraphs(const std::string &utf8)
{
    std::vector<std::pair<size_t, size_t>> paras;
    size_t start = 0;
    const size_t n = utf8.size();
    for (size_t i = 0; i < n;) {
        if (utf8[i] == '\r') {
            paras.emplace_back(start, i);
            i += (i + 1 < n && utf8[i + 1] == '\n') ? 2 : 1;
            start = i;
        } else if (utf8[i] == '\n') {
            paras.emplace_back(start, i);
            i += 1;
            start = i;
        } else if (i + 2 < n &&
                   static_cast<uint8_t>(utf8[i]) == 0xE2u &&
                   static_cast<uint8_t>(utf8[i + 1]) == 0x80u &&
                   static_cast<uint8_t>(utf8[i + 2]) == 0xA9u) {
            paras.emplace_back(start, i);
            i += 3;
            start = i;
        } else {
            i += 1;
        }
    }
    if (start < n || paras.empty()) {
        paras.emplace_back(start, n);
    }
    return paras;
}

std::wstring utf8_to_wstring_local(const std::string &s)
{
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return std::wstring();
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

bool read_file_bytes(const std::string &utf8_path, std::vector<uint8_t> *out)
{
    std::wstring wpath = utf8_to_wstring_local(utf8_path);
    HANDLE h = CreateFileW(wpath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > (128LL * 1024 * 1024)) {
        CloseHandle(h);
        return false;
    }
    out->resize(static_cast<size_t>(sz.QuadPart));
    DWORD read_bytes = 0;
    BOOL ok = ReadFile(h, out->data(), static_cast<DWORD>(out->size()), &read_bytes, nullptr);
    CloseHandle(h);
    return ok && read_bytes == out->size();
}

} /* namespace */

/* ============================================================================
 * SharedFontStore
 * ============================================================================ */

SharedFontStore::SharedFontStore()
{
    entries_.push_back(nullptr); /* id 0 is reserved (invalid) */
}

SharedFontStore::~SharedFontStore()
{
    for (auto &e : entries_) {
        if (!e) continue;
        for (auto &kv : e->sized_hb_ot) {
            if (kv.second) hb_font_destroy(kv.second);
        }
        if (e->face) hb_face_destroy(e->face);
        if (e->blob) hb_blob_destroy(e->blob);
    }
}

uint32_t SharedFontStore::load_font(const std::string &path_utf8,
                                    uint32_t face_index,
                                    const std::string &family_hint)
{
    std::string key = path_utf8 + "#" + std::to_string(face_index);
    {
        std::lock_guard<std::mutex> lk(mutex_);
        auto it = key_to_id_.find(key);
        if (it != key_to_id_.end()) return it->second;
    }

    auto bytes = std::make_shared<std::vector<uint8_t>>();
    if (!read_file_bytes(path_utf8, bytes.get())) {
        return 0;
    }

    hb_blob_t *blob = hb_blob_create(reinterpret_cast<const char *>(bytes->data()),
                                     static_cast<unsigned int>(bytes->size()),
                                     HB_MEMORY_MODE_READONLY,
                                     nullptr,
                                     nullptr);
    hb_blob_make_immutable(blob);

    hb_face_t *face = hb_face_create(blob, face_index);
    hb_face_make_immutable(face);

    auto entry = std::make_unique<FontEntry>();
    entry->meta.path_utf8 = path_utf8;
    entry->meta.face_index = face_index;
    entry->meta.family_name = family_hint;
    extract_ft_metadata(*bytes, face_index, &entry->meta);
    entry->bytes = std::move(bytes);
    entry->blob = blob;
    entry->face = face;

    std::lock_guard<std::mutex> lk(mutex_);
    auto it = key_to_id_.find(key);
    if (it != key_to_id_.end()) {
        hb_face_destroy(entry->face);
        hb_blob_destroy(entry->blob);
        return it->second;
    }
    uint32_t id = static_cast<uint32_t>(entries_.size());
    entry->meta.font_id = id;
    entries_.push_back(std::move(entry));
    key_to_id_[key] = id;
    return id;
}

hb_font_t *SharedFontStore::get_immutable_hb_ot_font(uint32_t font_id, float size_px)
{
    uint32_t sq = quantize_size_64(size_px);
    std::lock_guard<std::mutex> lk(mutex_);
    if (font_id == 0 || font_id >= entries_.size() || !entries_[font_id]) return nullptr;
    FontEntry &e = *entries_[font_id];
    auto it = e.sized_hb_ot.find(sq);
    if (it != e.sized_hb_ot.end()) return it->second;

    hb_font_t *font = hb_font_create(e.face);
    hb_ot_font_set_funcs(font);
    hb_font_set_scale(font, static_cast<int>(sq), static_cast<int>(sq));
    hb_font_set_ppem(font, static_cast<unsigned int>(std::lround(size_px)),
                     static_cast<unsigned int>(std::lround(size_px)));
    hb_font_make_immutable(font);
    e.sized_hb_ot[sq] = font;
    return font;
}

std::shared_ptr<const std::vector<uint8_t>> SharedFontStore::get_font_bytes(
    uint32_t font_id, uint32_t *out_face_index) const
{
    std::lock_guard<std::mutex> lk(mutex_);
    if (font_id == 0 || font_id >= entries_.size() || !entries_[font_id]) return nullptr;
    if (out_face_index) *out_face_index = entries_[font_id]->meta.face_index;
    return entries_[font_id]->bytes;
}

void SharedFontStore::get_font_vmetrics(uint32_t font_id, float size_px,
                                        float *ascent, float *descent, float *line_gap)
{
    hb_font_t *f = get_immutable_hb_ot_font(font_id, size_px);
    hb_font_extents_t ext{};
    if (f && hb_font_get_h_extents(f, &ext)) {
        *ascent = static_cast<float>(ext.ascender) / 64.0f;
        *descent = static_cast<float>(-ext.descender) / 64.0f;
        *line_gap = static_cast<float>(ext.line_gap) / 64.0f;
        if (*ascent <= 0.0f) *ascent = size_px * 0.85f;
        if (*descent < 0.0f) *descent = size_px * 0.25f;
    } else {
        *ascent = size_px * 0.85f;
        *descent = size_px * 0.25f;
        *line_gap = size_px * 0.15f;
    }
}

bool SharedFontStore::get_metadata(uint32_t font_id, FontMetadata *out) const
{
    std::lock_guard<std::mutex> lk(mutex_);
    if (font_id == 0 || font_id >= entries_.size() || !entries_[font_id] || !out) return false;
    *out = entries_[font_id]->meta;
    return true;
}

std::vector<FontMetadata> SharedFontStore::list_all_fonts() const
{
    std::lock_guard<std::mutex> lk(mutex_);
    std::vector<FontMetadata> out;
    for (size_t i = 1; i < entries_.size(); i++) {
        if (entries_[i]) out.push_back(entries_[i]->meta);
    }
    return out;
}

/* ============================================================================
 * ThreadTextContext
 * ============================================================================ */

ThreadTextContext::ThreadTextContext(const DWriteContext *dw, SharedFontStore *store)
    : dw_(dw), store_(store)
{
}

ThreadTextContext::~ThreadTextContext()
{
    for (auto &kv : hb_ft_fonts_) {
        if (kv.second) hb_font_destroy(kv.second);
    }
    for (auto &kv : ft_faces_) {
        if (kv.second.face) FT_Done_Face(kv.second.face);
    }
    if (hb_buf_) hb_buffer_destroy(hb_buf_);
    if (ft_lib_) FT_Done_FreeType(ft_lib_);
}

bool ThreadTextContext::init()
{
    if (FT_Init_FreeType(&ft_lib_) != 0 || !ft_lib_) return false;
    hb_buf_ = hb_buffer_create();
    if (!hb_buf_ || !hb_buffer_allocation_successful(hb_buf_)) return false;
    init_linebreak();
    init_graphemebreak();
    return true;
}

void ThreadTextContext::clear_shaping_cache()
{
    shaping_cache_.clear();
    total_shape_hits_ = 0;
    total_shape_misses_ = 0;
}

void ThreadTextContext::clear_atlas()
{
    atlas_pages_.clear();
    atlas_map_.clear();
}

void ThreadTextContext::clear_fallback_cache()
{
    fallback_cache_.clear();
}

FT_Face ThreadTextContext::get_ft_face(uint32_t font_id, float size_px)
{
    if (font_id == 0 || !ft_lib_ || !store_) return nullptr;
    uint32_t sq = quantize_size_64(size_px);

    auto it = ft_faces_.find(font_id);
    if (it == ft_faces_.end()) {
        uint32_t face_index = 0;
        auto bytes = store_->get_font_bytes(font_id, &face_index);
        if (!bytes) return nullptr;
        FT_Face face = nullptr;
        if (FT_New_Memory_Face(ft_lib_, bytes->data(), static_cast<FT_Long>(bytes->size()),
                               static_cast<FT_Long>(face_index), &face) != 0 ||
            !face) {
            return nullptr;
        }
        FtFaceSlot slot{};
        slot.face = face;
        slot.last_size_q64 = 0;
        it = ft_faces_.emplace(font_id, slot).first;
    }

    if (it->second.last_size_q64 != sq) {
        FT_Set_Char_Size(it->second.face, 0, static_cast<FT_F26Dot6>(sq), 72, 72);
        it->second.last_size_q64 = sq;
    }
    return it->second.face;
}

hb_font_t *ThreadTextContext::get_hb_ft_font(uint32_t font_id, float size_px, bool hinted)
{
    uint32_t sq = quantize_size_64(size_px);
    uint64_t key = (static_cast<uint64_t>(font_id) << 33) |
                   (static_cast<uint64_t>(sq) << 1) |
                   (hinted ? 1ULL : 0ULL);
    auto it = hb_ft_fonts_.find(key);
    if (it != hb_ft_fonts_.end()) {
        /* Make sure FT_Face size matches before shaping. */
        get_ft_face(font_id, size_px);
        hb_ft_font_changed(it->second);
        return it->second;
    }

    FT_Face face = get_ft_face(font_id, size_px);
    if (!face) return nullptr;
    hb_font_t *f = hb_ft_font_create(face, nullptr);
    hb_ft_font_set_load_flags(f, hinted ? FT_LOAD_DEFAULT : FT_LOAD_NO_HINTING);
    hb_ft_fonts_[key] = f;
    return f;
}

std::vector<ThreadTextContext::ShapedGlyph> ThreadTextContext::shape_slice(
    const std::string &para_utf8,
    size_t slice_start,
    size_t slice_len,
    uint32_t font_id,
    float size_px,
    hb_direction_t dir,
    hb_script_t script,
    const std::string &lang,
    const LayoutOptions &opt,
    LayoutResult *stats)
{
    std::string cache_key;
    if (opt.use_shaping_cache) {
        uint32_t sq = quantize_size_64(size_px);
        cache_key.reserve(slice_len + 48);
        cache_key.append(para_utf8, slice_start, slice_len);
        cache_key.push_back('\0');
        char meta_buf[64];
        int mn = std::snprintf(meta_buf, sizeof(meta_buf), "%u|%u|%d|%u|%d|%s",
                               font_id, sq, static_cast<int>(dir),
                               static_cast<unsigned int>(script),
                               static_cast<int>(opt.hb_mode),
                               lang.c_str());
        cache_key.append(meta_buf, static_cast<size_t>(std::max(0, mn)));

        auto it = shaping_cache_.find(cache_key);
        if (it != shaping_cache_.end()) {
            total_shape_hits_++;
            if (stats) stats->shaping_cache_hits++;
            /* Cached clusters are relative to slice_start; shift back to para offset. */
            std::vector<ShapedGlyph> out = it->second;
            for (auto &g : out) g.cluster_byte += static_cast<uint32_t>(slice_start);
            return out;
        }
        total_shape_misses_++;
        if (stats) stats->shaping_cache_misses++;
    }

    hb_font_t *hb_font = nullptr;
    if (opt.hb_mode == HbFontMode::HbOt) {
        hb_font = store_->get_immutable_hb_ot_font(font_id, size_px);
    } else {
        hb_font = get_hb_ft_font(font_id, size_px, opt.hb_mode == HbFontMode::HbFtHinted);
    }
    if (!hb_font) return {};

    hb_buffer_reset(hb_buf_);
    hb_buffer_set_cluster_level(hb_buf_, opt.cluster_level);
    hb_buffer_add_utf8(hb_buf_, para_utf8.data(), static_cast<int>(para_utf8.size()),
                       static_cast<unsigned int>(slice_start), static_cast<int>(slice_len));
    hb_buffer_set_direction(hb_buf_, dir);
    hb_buffer_set_script(hb_buf_, script);
    if (!lang.empty()) {
        hb_buffer_set_language(hb_buf_, hb_language_from_string(lang.data(), static_cast<int>(lang.size())));
    }
    hb_shape(hb_font, hb_buf_, nullptr, 0);

    unsigned int count = 0;
    const hb_glyph_info_t *infos = hb_buffer_get_glyph_infos(hb_buf_, &count);
    const hb_glyph_position_t *pos = hb_buffer_get_glyph_positions(hb_buf_, &count);

    std::vector<ShapedGlyph> result;
    result.reserve(count);
    for (unsigned int i = 0; i < count; i++) {
        ShapedGlyph g{};
        g.glyph_id = infos[i].codepoint;
        g.cluster_byte = infos[i].cluster;
        g.x_advance_26_6 = pos[i].x_advance;
        g.y_advance_26_6 = pos[i].y_advance;
        g.x_offset_26_6 = pos[i].x_offset;
        g.y_offset_26_6 = pos[i].y_offset;
        result.push_back(g);
    }

    if (opt.use_shaping_cache) {
        std::vector<ShapedGlyph> rel = result;
        for (auto &g : rel) {
            if (g.cluster_byte >= slice_start) g.cluster_byte -= static_cast<uint32_t>(slice_start);
        }
        shaping_cache_.emplace(std::move(cache_key), std::move(rel));
    }

    return result;
}

bool ThreadTextContext::layout_paragraph(const std::string &utf8_text,
                                         const LayoutOptions &opt,
                                         LayoutResult *out)
{
    if (!dw_ || !store_ || !out) return false;
    *out = LayoutResult{};
    const double t_total_0 = poc_now_us();

    /* Stage 1: Paragraph segmentation. */
    auto paras = split_paragraphs(utf8_text);

    /* Ensure default base font is available for .notdef fallback. */
    FallbackMapResult base_fb = dw_->resolve_family(opt.base_family);
    uint32_t default_font_id = 0;
    if (base_fb.found) {
        default_font_id = store_->load_font(base_fb.font_path_utf8, base_fb.face_index, base_fb.family_name_utf8);
    }

    std::unordered_set<uint32_t> used_fonts_set;
    float y_cursor = 0.0f;

    for (const auto &pr : paras) {
        std::string para = utf8_text.substr(pr.first, pr.second - pr.first);
        if (para.empty()) {
            LayoutLine empty_line{};
            empty_line.ascent = opt.size_px * 0.85f;
            empty_line.descent = opt.size_px * 0.25f;
            empty_line.line_height = opt.size_px * 1.3f;
            empty_line.baseline_y = y_cursor + empty_line.ascent;
            y_cursor += empty_line.line_height;
            out->lines.push_back(std::move(empty_line));
            continue;
        }

        /* Stage 2: Bidirectional analysis (SheenBidi). */
        const double t_bidi_0 = poc_now_us();
        SBCodepointSequence seq{SBStringEncodingUTF8, para.data(), para.size()};
        SBAlgorithmRef algo = SBAlgorithmCreate(&seq);
        if (!algo) return false;
        SBParagraphRef sb_para = SBAlgorithmCreateParagraph(
            algo, 0, para.size(), opt.base_rtl ? SBLevelDefaultRTL : SBLevelDefaultLTR);
        if (!sb_para) {
            SBAlgorithmRelease(algo);
            return false;
        }
        const SBLevel *levels = SBParagraphGetLevelsPtr(sb_para);
        const SBLevel para_base_level = SBParagraphGetBaseLevel(sb_para);
        out->timings.paragraph_bidi_us += (poc_now_us() - t_bidi_0);

        /* Stage 3: Script segmentation (SheenBidi SBScriptLocator, UAX #24). */
        const double t_script_0 = poc_now_us();
        std::vector<hb_script_t> byte_script(para.size(), HB_SCRIPT_COMMON);
        SBScriptLocatorRef loc = SBScriptLocatorCreate();
        SBScriptLocatorLoadCodepoints(loc, &seq);
        while (SBScriptLocatorMoveNext(loc)) {
            const SBScriptAgent *ag = SBScriptLocatorGetAgent(loc);
            SBUInt32 tag = SBScriptGetUnicodeTag(ag->script);
            hb_script_t hs = tag ? hb_script_from_iso15924_tag(tag) : HB_SCRIPT_COMMON;
            size_t end = std::min(para.size(), static_cast<size_t>(ag->offset + ag->length));
            for (size_t k = ag->offset; k < end; k++) {
                byte_script[k] = hs;
            }
        }
        SBScriptLocatorRelease(loc);
        out->timings.script_us += (poc_now_us() - t_script_0);

        /* Stage 4: Font selection & fallback via DirectWrite IDWriteFontFallback::MapCharacters. */
        const double t_fb_0 = poc_now_us();
        std::vector<size_t> u16_to_u8;
        std::u16string para_u16 = poc_utf8_to_utf16(para, &u16_to_u8);

        std::vector<uint32_t> byte_font_id(para.size(), default_font_id);
        std::vector<float> byte_font_scale(para.size(), 1.0f);

        uint32_t u16_pos = 0;
        while (u16_pos < para_u16.size()) {
            /* Decode one UTF-16 codepoint for per-codepoint fallback cache lookup (Text §8). */
            uint32_t cp = para_u16[u16_pos];
            uint32_t cp_u16_len = 1u;
            if (cp >= 0xD800u && cp <= 0xDBFFu && u16_pos + 1 < para_u16.size()) {
                uint32_t lo = para_u16[u16_pos + 1];
                if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                    cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                    cp_u16_len = 2u;
                }
            }

            if (opt.use_fallback_cache) {
                char ck[96];
                int cn = std::snprintf(ck, sizeof(ck), "%06X|%s|%s", cp, opt.lang.c_str(), opt.base_family.c_str());
                auto cit = fallback_cache_.find(std::string(ck, static_cast<size_t>(std::max(0, cn))));
                if (cit != fallback_cache_.end()) {
                    const auto &ce = cit->second;
                    uint32_t next_u16 = std::min(static_cast<uint32_t>(para_u16.size()), u16_pos + cp_u16_len);
                    uint32_t fid = ce.found ? ce.font_id : default_font_id;
                    if (!ce.found) out->missing_glyph_runs++;
                    size_t b0 = u16_to_u8[u16_pos];
                    size_t b1 = u16_to_u8[next_u16];
                    for (size_t b = b0; b < b1 && b < para.size(); b++) {
                        byte_font_id[b] = fid;
                        byte_font_scale[b] = ce.scale;
                    }
                    if (fid != 0) used_fonts_set.insert(fid);
                    u16_pos = next_u16;
                    continue;
                }
            }

            FallbackMapResult fb = dw_->map_characters(
                para_u16, u16_pos, opt.base_family, opt.lang, para_base_level != 0);
            uint32_t mapped_len = fb.mapped_utf16_len > 0 ? fb.mapped_utf16_len : cp_u16_len;
            uint32_t next_u16 = std::min(static_cast<uint32_t>(para_u16.size()), u16_pos + mapped_len);

            uint32_t fid = default_font_id;
            float fscale = 1.0f;
            if (fb.found) {
                fid = store_->load_font(fb.font_path_utf8, fb.face_index, fb.family_name_utf8);
                fscale = fb.scale > 0.0f ? fb.scale : 1.0f;
                if (fid == 0) fid = default_font_id;
            } else {
                out->missing_glyph_runs++;
            }

            if (opt.use_fallback_cache) {
                uint32_t scan = u16_pos;
                while (scan < next_u16) {
                    uint32_t scp = para_u16[scan];
                    uint32_t slen = 1u;
                    if (scp >= 0xD800u && scp <= 0xDBFFu && scan + 1 < next_u16) {
                        uint32_t lo = para_u16[scan + 1];
                        if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                            scp = 0x10000u + (((scp - 0xD800u) << 10) | (lo - 0xDC00u));
                            slen = 2u;
                        }
                    }
                    char ck[96];
                    int cn = std::snprintf(ck, sizeof(ck), "%06X|%s|%s", scp, opt.lang.c_str(), opt.base_family.c_str());
                    fallback_cache_[std::string(ck, static_cast<size_t>(std::max(0, cn)))] =
                        CachedFallbackEntry{fid, fscale, fb.found};
                    scan += slen;
                }
            }

            size_t b0 = u16_to_u8[u16_pos];
            size_t b1 = u16_to_u8[next_u16];
            for (size_t b = b0; b < b1 && b < para.size(); b++) {
                byte_font_id[b] = fid;
                byte_font_scale[b] = fscale;
            }
            if (fid != 0) used_fonts_set.insert(fid);
            u16_pos = next_u16;
        }
        out->timings.fallback_us += (poc_now_us() - t_fb_0);

        /* Combine (bidi_level, script, font_id, font_scale) into uniform item runs. */
        std::vector<ItemRun> runs;
        size_t cur = 0;
        while (cur < para.size()) {
            uint8_t lv = levels[cur];
            hb_script_t sc = byte_script[cur];
            uint32_t fid = byte_font_id[cur];
            float fsc = byte_font_scale[cur];
            size_t end = cur + 1;
            while (end < para.size() &&
                   levels[end] == lv &&
                   byte_script[end] == sc &&
                   byte_font_id[end] == fid &&
                   std::fabs(byte_font_scale[end] - fsc) < 1e-4f) {
                end++;
            }
            runs.push_back(ItemRun{cur, end, lv, sc, fid, fsc});
            cur = end;
        }

        /* Stage 5: Initial full-paragraph shaping (HarfBuzz) to compute cluster advances for wrapping. */
        const double t_shape_0 = poc_now_us();
        std::vector<std::vector<ShapedGlyph>> run_glyphs(runs.size());
        std::vector<float> byte_advance(para.size(), 0.0f);

        for (size_t r = 0; r < runs.size(); r++) {
            const ItemRun &ir = runs[r];
            hb_direction_t dir = (ir.bidi_level & 1u) ? HB_DIRECTION_RTL : HB_DIRECTION_LTR;
            run_glyphs[r] = shape_slice(para, ir.byte_start, ir.byte_end - ir.byte_start,
                                        ir.font_id, opt.size_px * ir.font_scale,
                                        dir, ir.script, opt.lang, opt, out);
            for (const auto &g : run_glyphs[r]) {
                if (g.cluster_byte < para.size()) {
                    byte_advance[g.cluster_byte] += static_cast<float>(g.x_advance_26_6) / 64.0f;
                }
            }
        }
        out->timings.shaping_us += (poc_now_us() - t_shape_0);

        /* Stage 6: Line breaking (libunibreak UAX #14 + grapheme fallback). */
        const double t_lb_0 = poc_now_us();
        std::vector<char> line_brks(para.size(), LINEBREAK_NOBREAK);
        std::vector<char> graph_brks(para.size(), GRAPHEMEBREAK_NOBREAK);
        set_linebreaks_utf8(reinterpret_cast<const utf8_t *>(para.data()), para.size(),
                            opt.lang.c_str(), line_brks.data());
        set_graphemebreaks_utf8(reinterpret_cast<const utf8_t *>(para.data()), para.size(),
                                opt.lang.c_str(), graph_brks.data());

        struct LineSpan {
            size_t start;
            size_t end;
        };
        std::vector<LineSpan> line_spans;
        size_t line_start = 0;
        while (line_start < para.size()) {
            float acc_w = 0.0f;
            float non_ws_w = 0.0f;
            size_t last_allow_end = 0;
            size_t last_graph_end = 0;
            size_t pos = line_start;
            bool broke = false;

            while (pos < para.size()) {
                /* Advance one UTF-8 codepoint. */
                uint8_t c = static_cast<uint8_t>(para[pos]);
                size_t cp_len = 1;
                if ((c & 0xE0u) == 0xC0u) cp_len = 2;
                else if ((c & 0xF0u) == 0xE0u) cp_len = 3;
                else if ((c & 0xF8u) == 0xF0u) cp_len = 4;
                if (pos + cp_len > para.size()) cp_len = para.size() - pos;

                float cp_adv = 0.0f;
                for (size_t k = 0; k < cp_len; k++) cp_adv += byte_advance[pos + k];
                acc_w += cp_adv;
                if (!is_ascii_space_or_tab(para[pos])) {
                    non_ws_w = acc_w;
                }

                size_t next_pos = pos + cp_len;
                char lb = line_brks[next_pos - 1];
                char gb = graph_brks[next_pos - 1];

                if (non_ws_w > opt.max_width_px && pos > line_start) {
                    if (last_allow_end > line_start) {
                        line_spans.push_back(LineSpan{line_start, last_allow_end});
                        line_start = last_allow_end;
                    } else if (last_graph_end > line_start) {
                        line_spans.push_back(LineSpan{line_start, last_graph_end});
                        line_start = last_graph_end;
                    } else {
                        line_spans.push_back(LineSpan{line_start, pos});
                        line_start = pos;
                    }
                    broke = true;
                    break;
                }

                if (lb == LINEBREAK_MUSTBREAK) {
                    line_spans.push_back(LineSpan{line_start, next_pos});
                    line_start = next_pos;
                    broke = true;
                    break;
                }
                if (lb == LINEBREAK_ALLOWBREAK) {
                    last_allow_end = next_pos;
                }
                if (gb == GRAPHEMEBREAK_BREAK) {
                    last_graph_end = next_pos;
                }
                pos = next_pos;
            }
            if (!broke) {
                line_spans.push_back(LineSpan{line_start, para.size()});
                break;
            }
        }

        /* Stage 7: Per-line visual bidi reordering (UAX #9 L1-L2 via SheenBidi) and positioning. */
        for (const auto &ls : line_spans) {
            /* Trim trailing ASCII spaces visually for measurement/alignment. */
            size_t vis_end = ls.end;
            while (vis_end > ls.start && is_ascii_space_or_tab(para[vis_end - 1])) {
                vis_end--;
            }

            LayoutLine lline{};
            lline.byte_start = pr.first + ls.start;
            lline.byte_end = pr.first + ls.end;

            float max_ascent = opt.size_px * 0.85f;
            float max_descent = opt.size_px * 0.25f;
            float max_gap = opt.size_px * 0.12f;

            if (vis_end > ls.start) {
                SBLineRef sb_line = SBParagraphCreateLine(sb_para, ls.start, vis_end - ls.start);
                SBUInteger sb_run_count = sb_line ? SBLineGetRunCount(sb_line) : 0;
                const SBRun *sb_runs = sb_line ? SBLineGetRunsPtr(sb_line) : nullptr;

                float pen_x = 0.0f;
                for (SBUInteger sr = 0; sr < sb_run_count; sr++) {
                    size_t r_start = sb_runs[sr].offset;
                    size_t r_end = sb_runs[sr].offset + sb_runs[sr].length;
                    bool is_rtl_run = (sb_runs[sr].level & 1u) != 0;

                    /* Collect overlapping item runs inside [r_start, r_end). */
                    std::vector<size_t> sub_indices;
                    for (size_t ri = 0; ri < runs.size(); ri++) {
                        if (runs[ri].byte_end <= r_start) continue;
                        if (runs[ri].byte_start >= r_end) break;
                        sub_indices.push_back(ri);
                    }
                    if (is_rtl_run) {
                        std::reverse(sub_indices.begin(), sub_indices.end());
                    }

                    for (size_t ri : sub_indices) {
                        const ItemRun &ir = runs[ri];
                        size_t s0 = std::max(ir.byte_start, r_start);
                        size_t s1 = std::min(ir.byte_end, r_end);
                        if (s1 <= s0) continue;

                        float eff_size = opt.size_px * ir.font_scale;
                        float asc = 0.0f, desc = 0.0f, gap = 0.0f;
                        store_->get_font_vmetrics(ir.font_id, eff_size, &asc, &desc, &gap);
                        max_ascent = std::max(max_ascent, asc);
                        max_descent = std::max(max_descent, desc);
                        max_gap = std::max(max_gap, gap);

                        const std::vector<ShapedGlyph> *glyphs_ptr = nullptr;
                        std::vector<ShapedGlyph> reshaped;
                        if (s0 == ir.byte_start && s1 == ir.byte_end) {
                            glyphs_ptr = &run_glyphs[ri];
                        } else {
                            /* Re-shape split run slice so Arabic joining / kerning at line edges stay exact. */
                            const double t_rs0 = poc_now_us();
                            hb_direction_t dir = is_rtl_run ? HB_DIRECTION_RTL : HB_DIRECTION_LTR;
                            reshaped = shape_slice(para, s0, s1 - s0, ir.font_id, eff_size,
                                                   dir, ir.script, opt.lang, opt, out);
                            out->timings.shaping_us += (poc_now_us() - t_rs0);
                            glyphs_ptr = &reshaped;
                        }

                        for (const auto &g : *glyphs_ptr) {
                            PositionedGlyph pg{};
                            pg.font_id = ir.font_id;
                            pg.glyph_id = g.glyph_id;
                            pg.cluster_byte = static_cast<uint32_t>(pr.first + g.cluster_byte);
                            pg.x = pen_x + static_cast<float>(g.x_offset_26_6) / 64.0f;
                            pg.y = -static_cast<float>(g.y_offset_26_6) / 64.0f;
                            pg.x_advance = static_cast<float>(g.x_advance_26_6) / 64.0f;
                            pg.size_px = eff_size;
                            lline.glyphs.push_back(pg);
                            pen_x += pg.x_advance;
                        }
                    }
                }
                if (sb_line) SBLineRelease(sb_line);

                lline.width = pen_x;
                if (para_base_level != 0 && lline.width < opt.max_width_px) {
                    float shift = opt.max_width_px - lline.width;
                    for (auto &pg : lline.glyphs) pg.x += shift;
                }
            }

            lline.ascent = max_ascent;
            lline.descent = max_descent;
            lline.line_height = std::ceil(max_ascent + max_descent + std::max(2.0f, max_gap));
            lline.baseline_y = y_cursor + max_ascent;
            y_cursor += lline.line_height;
            out->total_width = std::max(out->total_width, lline.width);
            out->lines.push_back(std::move(lline));
        }

        out->timings.linebreak_reorder_us += (poc_now_us() - t_lb_0);
        SBParagraphRelease(sb_para);
        SBAlgorithmRelease(algo);
    }

    out->total_height = y_cursor;
    out->used_font_ids.assign(used_fonts_set.begin(), used_fonts_set.end());
    std::sort(out->used_font_ids.begin(), out->used_font_ids.end());
    out->timings.total_us = poc_now_us() - t_total_0;
    return true;
}

const ThreadTextContext::AtlasGlyph *ThreadTextContext::get_or_rasterize_glyph(
    uint32_t font_id,
    uint32_t glyph_id,
    float size_px,
    int subpixel_q,
    bool light_hinting,
    LayoutResult *stats)
{
    uint32_t sq = quantize_size_64(size_px);
    uint64_t key = (static_cast<uint64_t>(font_id & 0xFFFu) << 52) |
                   (static_cast<uint64_t>(glyph_id & 0xFFFFFu) << 32) |
                   (static_cast<uint64_t>(sq & 0xFFFFFu) << 12) |
                   (static_cast<uint64_t>(subpixel_q & 3) << 2) |
                   (light_hinting ? 1ULL : 0ULL);

    auto it = atlas_map_.find(key);
    if (it != atlas_map_.end()) {
        if (stats) stats->atlas_hits++;
        return &it->second;
    }

    if (stats) stats->atlas_misses++;
    const double t0 = poc_now_us();

    FT_Face face = get_ft_face(font_id, size_px);
    if (!face) return nullptr;

    FT_Vector delta{};
    delta.x = static_cast<FT_Pos>(subpixel_q) * 16; /* 16 / 64 = 0.25 px */
    delta.y = 0;
    FT_Set_Transform(face, nullptr, &delta);

    FT_Int32 flags = light_hinting ? (FT_LOAD_TARGET_LIGHT | FT_LOAD_RENDER)
                                   : (FT_LOAD_NO_HINTING | FT_LOAD_RENDER);
    FT_Error err = FT_Load_Glyph(face, glyph_id, flags);
    FT_Set_Transform(face, nullptr, nullptr);
    if (err != 0) return nullptr;

    const FT_GlyphSlot slot = face->glyph;
    const FT_Bitmap &bm = slot->bitmap;
    int bw = static_cast<int>(bm.width);
    int bh = static_cast<int>(bm.rows);

    AtlasGlyph ag{};
    ag.w = bw;
    ag.h = bh;
    ag.bearing_x = slot->bitmap_left;
    ag.bearing_y = slot->bitmap_top;

    if (bw > 0 && bh > 0 && bm.pixel_mode == FT_PIXEL_MODE_GRAY) {
        if (atlas_pages_.empty()) {
            AtlasPage page{};
            page.pixels.assign(static_cast<size_t>(page.width) * static_cast<size_t>(page.height), 0u);
            atlas_pages_.push_back(std::move(page));
        }

        AtlasPage *page = &atlas_pages_.back();
        if (page->cursor_x + bw + 1 >= page->width) {
            page->cursor_x = 1;
            page->cursor_y += page->row_h + 1;
            page->row_h = 0;
        }
        if (page->cursor_y + bh + 1 >= page->height) {
            AtlasPage new_page{};
            new_page.pixels.assign(static_cast<size_t>(new_page.width) * static_cast<size_t>(new_page.height), 0u);
            atlas_pages_.push_back(std::move(new_page));
            page = &atlas_pages_.back();
        }

        ag.page = static_cast<uint32_t>(atlas_pages_.size() - 1);
        ag.x = page->cursor_x;
        ag.y = page->cursor_y;

        for (int row = 0; row < bh; row++) {
            const uint8_t *src = bm.buffer + row * bm.pitch;
            uint8_t *dst = page->pixels.data() + (ag.y + row) * page->width + ag.x;
            std::memcpy(dst, src, static_cast<size_t>(bw));
        }

        page->cursor_x += bw + 1;
        page->row_h = std::max(page->row_h, bh);
    }

    const double dt_us = poc_now_us() - t0;
    if (stats) stats->cold_glyph_raster_us.push_back(dt_us);

    auto res = atlas_map_.emplace(key, ag);
    return &res.first->second;
}

bool ThreadTextContext::rasterize_layout(const LayoutResult &layout,
                                         const LayoutOptions &opt,
                                         int pad_px,
                                         RgbaImage *out_img,
                                         LayoutResult *stats_out)
{
    if (!out_img) return false;
    const double t0 = poc_now_us();

    int img_w = static_cast<int>(std::ceil(opt.max_width_px)) + pad_px * 2;
    int img_h = std::max(32, static_cast<int>(std::ceil(layout.total_height)) + pad_px * 2);

    out_img->width = img_w;
    out_img->height = img_h;
    out_img->pixels.assign(static_cast<size_t>(img_w) * static_cast<size_t>(img_h) * 4u, 255u);

    const uint8_t ink_r = 20, ink_g = 20, ink_b = 26;

    for (const auto &line : layout.lines) {
        const float base_y = static_cast<float>(pad_px) + line.baseline_y;
        for (const auto &g : line.glyphs) {
            float fx = static_cast<float>(pad_px) + g.x;
            float fy = base_y + g.y;
            int ix = static_cast<int>(std::floor(fx));
            int iy = static_cast<int>(std::lround(fy));
            int subq = 0;
            if (opt.subpixel_q4) {
                float frac = fx - static_cast<float>(ix);
                subq = std::clamp(static_cast<int>(std::floor(frac * 4.0f)), 0, 3);
            }

            const AtlasGlyph *ag = get_or_rasterize_glyph(
                g.font_id, g.glyph_id, g.size_px, subq, opt.light_hinting, stats_out);
            if (!ag || ag->w <= 0 || ag->h <= 0) continue;

            const AtlasPage &page = atlas_pages_[ag->page];
            int dst_x0 = ix + ag->bearing_x;
            int dst_y0 = iy - ag->bearing_y;

            for (int row = 0; row < ag->h; row++) {
                int dy = dst_y0 + row;
                if (dy < 0 || dy >= img_h) continue;
                const uint8_t *src_row = page.pixels.data() + (ag->y + row) * page.width + ag->x;
                uint8_t *dst_row = out_img->pixels.data() + (static_cast<size_t>(dy) * static_cast<size_t>(img_w)) * 4u;
                for (int col = 0; col < ag->w; col++) {
                    int dx = dst_x0 + col;
                    if (dx < 0 || dx >= img_w) continue;
                    uint8_t a = src_row[col];
                    if (a == 0) continue;
                    uint8_t *px = dst_row + static_cast<size_t>(dx) * 4u;
                    uint32_t inv = 255u - a;
                    px[0] = static_cast<uint8_t>((ink_r * a + px[0] * inv + 127u) / 255u);
                    px[1] = static_cast<uint8_t>((ink_g * a + px[1] * inv + 127u) / 255u);
                    px[2] = static_cast<uint8_t>((ink_b * a + px[2] * inv + 127u) / 255u);
                    px[3] = 255u;
                }
            }
        }
    }

    const double dt = poc_now_us() - t0;
    if (stats_out) {
        stats_out->timings.raster_composite_us += dt;
        stats_out->timings.total_us += dt;
    }
    return true;
}

/* ============================================================================
 * Image Composition Utilities
 * ============================================================================ */

RgbaImage poc_compose_side_by_side(const RgbaImage &left_poc,
                                   const RgbaImage &right_dw,
                                   int gap_px)
{
    int w = left_poc.width + gap_px + right_dw.width;
    int h = std::max(left_poc.height, right_dw.height);
    RgbaImage out;
    out.width = w;
    out.height = h;
    out.pixels.assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 245u);

    auto blit = [&](const RgbaImage &src, int ox) {
        for (int y = 0; y < src.height; y++) {
            const uint8_t *s = src.pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(src.width) * 4u;
            uint8_t *d = out.pixels.data() + (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(ox)) * 4u;
            std::memcpy(d, s, static_cast<size_t>(src.width) * 4u);
        }
    };
    blit(left_poc, 0);
    blit(right_dw, left_poc.width + gap_px);

    /* Draw thin vertical separator in the gap. */
    int sep_x = left_poc.width + gap_px / 2;
    for (int y = 0; y < h; y++) {
        uint8_t *px = out.pixels.data() + (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(sep_x)) * 4u;
        px[0] = 190; px[1] = 195; px[2] = 205; px[3] = 255;
    }
    return out;
}

RgbaImage poc_stack_vertical(const std::vector<RgbaImage> &rows, int pad_px)
{
    int max_w = 1;
    int total_h = pad_px;
    for (const auto &r : rows) {
        max_w = std::max(max_w, r.width);
        total_h += r.height + pad_px;
    }
    RgbaImage out;
    out.width = max_w;
    out.height = total_h;
    out.pixels.assign(static_cast<size_t>(max_w) * static_cast<size_t>(total_h) * 4u, 238u);

    int y_off = pad_px;
    for (const auto &r : rows) {
        for (int y = 0; y < r.height; y++) {
            const uint8_t *s = r.pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(r.width) * 4u;
            uint8_t *d = out.pixels.data() + static_cast<size_t>(y_off + y) * static_cast<size_t>(max_w) * 4u;
            std::memcpy(d, s, static_cast<size_t>(r.width) * 4u);
        }
        /* Thin bottom divider line */
        int div_y = y_off + r.height + pad_px / 2;
        if (div_y < total_h) {
            uint8_t *d = out.pixels.data() + static_cast<size_t>(div_y) * static_cast<size_t>(max_w) * 4u;
            for (int x = 0; x < max_w; x++) {
                d[x * 4 + 0] = 200; d[x * 4 + 1] = 204; d[x * 4 + 2] = 212; d[x * 4 + 3] = 255;
            }
        }
        y_off += r.height + pad_px;
    }
    return out;
}
