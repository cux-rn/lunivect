/* PoC-T1: Complete 9-stage text layout & rasterization pipeline
 * (Paragraph -> SheenBidi -> SBScriptLocator -> DirectWrite Fallback -> HarfBuzz ->
 *  libunibreak -> Line Reorder -> FreeType Atlas -> RGBA8 Canvas).
 * Experimental PoC code -- must not be referenced or copied by src/.
 * SPDX-License-Identifier: MIT */

#ifndef POC_T1_TEXT_PIPELINE_H
#define POC_T1_TEXT_PIPELINE_H

#include "dwrite_fallback.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <ft2build.h>
#include FT_FREETYPE_H
#include <hb.h>

enum class HbFontMode {
    HbOt = 0,          /* HarfBuzz built-in OpenType font functions */
    HbFtUnhinted = 1,  /* hb-ft with FT_LOAD_NO_HINTING */
    HbFtHinted = 2     /* hb-ft with FT_LOAD_DEFAULT (hinted) */
};

struct FontMetadata {
    uint32_t font_id = 0;
    std::string path_utf8;
    uint32_t face_index = 0;
    std::string family_name;
    std::string version_string;
    std::string postscript_name;
};

struct PositionedGlyph {
    uint32_t font_id = 0;
    uint32_t glyph_id = 0;
    uint32_t cluster_byte = 0;
    float x = 0.0f;
    float y = 0.0f;
    float x_advance = 0.0f;
    float size_px = 0.0f;
};

struct LayoutLine {
    size_t byte_start = 0;
    size_t byte_end = 0;
    float width = 0.0f;
    float ascent = 0.0f;
    float descent = 0.0f;
    float line_height = 0.0f;
    float baseline_y = 0.0f;
    std::vector<PositionedGlyph> glyphs;
};

struct StageTimingsUs {
    double paragraph_bidi_us = 0.0;
    double script_us = 0.0;
    double fallback_us = 0.0;
    double shaping_us = 0.0;
    double linebreak_reorder_us = 0.0;
    double raster_composite_us = 0.0;
    double total_us = 0.0;
};

struct LayoutResult {
    std::vector<LayoutLine> lines;
    float total_width = 0.0f;
    float total_height = 0.0f;
    uint32_t missing_glyph_runs = 0;
    uint32_t shaping_cache_hits = 0;
    uint32_t shaping_cache_misses = 0;
    uint32_t atlas_hits = 0;
    uint32_t atlas_misses = 0;
    std::vector<uint32_t> used_font_ids;
    std::vector<double> cold_glyph_raster_us; /* per-glyph cold rasterization times */
    StageTimingsUs timings;
};

struct LayoutOptions {
    std::string base_family = "Segoe UI";
    std::string lang = "en-US";
    bool base_rtl = false;
    float size_px = 20.0f;
    float max_width_px = 380.0f;
    HbFontMode hb_mode = HbFontMode::HbOt;
    bool use_shaping_cache = false;
    bool use_fallback_cache = true;
    bool light_hinting = false; /* false = FT_LOAD_NO_HINTING, true = FT_LOAD_TARGET_LIGHT */
    bool subpixel_q4 = true;
    hb_buffer_cluster_level_t cluster_level = HB_BUFFER_CLUSTER_LEVEL_MONOTONE_GRAPHEMES;
};

/* Thread-safe immutable font data and hb-ot font cache shared across worker threads. */
class SharedFontStore {
public:
    SharedFontStore();
    ~SharedFontStore();

    SharedFontStore(const SharedFontStore &) = delete;
    SharedFontStore &operator=(const SharedFontStore &) = delete;

    /* Load (or fetch cached) font file by path + face index. Returns 0 on failure. */
    uint32_t load_font(const std::string &path_utf8, uint32_t face_index, const std::string &family_hint);

    /* Thread-safe: returns immutable hb_font_t* (hb-ot) at the requested pixel size. */
    hb_font_t *get_immutable_hb_ot_font(uint32_t font_id, float size_px);

    /* Thread-safe: returns raw font file bytes for per-thread FT_New_Memory_Face. */
    std::shared_ptr<const std::vector<uint8_t>> get_font_bytes(uint32_t font_id, uint32_t *out_face_index) const;

    /* Thread-safe: returns ascender/descender/height in pixels for size_px using hb_font_get_h_extents. */
    void get_font_vmetrics(uint32_t font_id, float size_px, float *ascent, float *descent, float *line_gap);

    /* Thread-safe metadata query. */
    bool get_metadata(uint32_t font_id, FontMetadata *out) const;
    std::vector<FontMetadata> list_all_fonts() const;

private:
    struct FontEntry {
        FontMetadata meta;
        std::shared_ptr<std::vector<uint8_t>> bytes;
        hb_blob_t *blob = nullptr;
        hb_face_t *face = nullptr;
        std::unordered_map<uint32_t, hb_font_t *> sized_hb_ot; /* key = size_q64 */
    };

    mutable std::mutex mutex_;
    std::unordered_map<std::string, uint32_t> key_to_id_;
    std::vector<std::unique_ptr<FontEntry>> entries_;
};

/* Per-thread FreeType library, faces, HarfBuzz buffer, shaping cache and glyph atlas.
 * Never share an instance of ThreadTextContext across threads! */
class ThreadTextContext {
public:
    ThreadTextContext(const DWriteContext *dw, SharedFontStore *store);
    ~ThreadTextContext();

    ThreadTextContext(const ThreadTextContext &) = delete;
    ThreadTextContext &operator=(const ThreadTextContext &) = delete;

    bool init();
    void clear_shaping_cache();
    void clear_atlas();
    void clear_fallback_cache();

    /* Run stages 1..7 (layout + shaping + line breaking + bidi line reorder). */
    bool layout_paragraph(const std::string &utf8_text,
                          const LayoutOptions &opt,
                          LayoutResult *out);

    /* Run stages 8..9 (FreeType rasterization into R8 atlas + composite to RGBA8). */
    bool rasterize_layout(const LayoutResult &layout,
                          const LayoutOptions &opt,
                          int pad_px,
                          RgbaImage *out_img,
                          LayoutResult *stats_out);

    /* Access per-thread FT_Face (for hb-ft comparison or GDEF/metrics inspection). */
    FT_Face get_ft_face(uint32_t font_id, float size_px);

    /* Access per-thread hb_font_t for hb-ft mode. */
    hb_font_t *get_hb_ft_font(uint32_t font_id, float size_px, bool hinted);

    uint64_t total_shaping_cache_hits() const { return total_shape_hits_; }
    uint64_t total_shaping_cache_misses() const { return total_shape_misses_; }
    uint32_t atlas_page_count() const { return static_cast<uint32_t>(atlas_pages_.size()); }
    uint32_t atlas_cached_glyphs() const { return static_cast<uint32_t>(atlas_map_.size()); }

private:
    struct ShapedGlyph {
        uint32_t glyph_id = 0;
        uint32_t cluster_byte = 0;
        int32_t x_advance_26_6 = 0;
        int32_t y_advance_26_6 = 0;
        int32_t x_offset_26_6 = 0;
        int32_t y_offset_26_6 = 0;
    };

    struct AtlasGlyph {
        uint32_t page = 0;
        int x = 0;
        int y = 0;
        int w = 0;
        int h = 0;
        int bearing_x = 0;
        int bearing_y = 0;
    };

    struct AtlasPage {
        int width = 1024;
        int height = 1024;
        int cursor_x = 1;
        int cursor_y = 1;
        int row_h = 0;
        std::vector<uint8_t> pixels;
    };

    struct FtFaceSlot {
        FT_Face face = nullptr;
        uint32_t last_size_q64 = 0;
    };

    std::vector<ShapedGlyph> shape_slice(const std::string &para_utf8,
                                         size_t slice_start,
                                         size_t slice_len,
                                         uint32_t font_id,
                                         float size_px,
                                         hb_direction_t dir,
                                         hb_script_t script,
                                         const std::string &lang,
                                         const LayoutOptions &opt,
                                         LayoutResult *stats);

    const AtlasGlyph *get_or_rasterize_glyph(uint32_t font_id,
                                             uint32_t glyph_id,
                                             float size_px,
                                             int subpixel_q,
                                             bool light_hinting,
                                             LayoutResult *stats);

    struct CachedFallbackEntry {
        uint32_t font_id = 0;
        float scale = 1.0f;
        bool found = false;
    };

    const DWriteContext *dw_ = nullptr;
    SharedFontStore *store_ = nullptr;
    FT_Library ft_lib_ = nullptr;
    hb_buffer_t *hb_buf_ = nullptr;

    std::unordered_map<uint32_t, FtFaceSlot> ft_faces_;
    std::unordered_map<uint64_t, hb_font_t *> hb_ft_fonts_;
    std::unordered_map<std::string, std::vector<ShapedGlyph>> shaping_cache_;
    std::unordered_map<std::string, CachedFallbackEntry> fallback_cache_;

    std::vector<AtlasPage> atlas_pages_;
    std::unordered_map<uint64_t, AtlasGlyph> atlas_map_;

    uint64_t total_shape_hits_ = 0;
    uint64_t total_shape_misses_ = 0;
};

/* Utility: side-by-side comparison PNG image composer. */
RgbaImage poc_compose_side_by_side(const RgbaImage &left_poc,
                                   const RgbaImage &right_dw,
                                   int gap_px = 16);

/* Utility: stack multiple images vertically with thin divider lines. */
RgbaImage poc_stack_vertical(const std::vector<RgbaImage> &rows, int pad_px = 6);

double poc_now_us();

#endif /* POC_T1_TEXT_PIPELINE_H */
