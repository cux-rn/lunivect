/* PoC-T1: DirectWrite system font fallback (IDWriteFontFallback::MapCharacters)
 * and DirectWrite + Direct2D reference paragraph rasterizer.
 * Experimental PoC code -- must not be referenced or copied by src/.
 * SPDX-License-Identifier: MIT */

#ifndef POC_T1_DWRITE_FALLBACK_H
#define POC_T1_DWRITE_FALLBACK_H

#include <cstdint>
#include <string>
#include <vector>

struct FallbackMapResult {
    uint32_t mapped_utf16_len = 0;
    bool found = false;
    std::string font_path_utf8;
    std::string family_name_utf8;
    uint32_t face_index = 0;
    float scale = 1.0f;
};

struct RgbaImage {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> pixels; /* RGBA8, top-down */
};

struct DWriteRenderMetrics {
    float layout_width = 0.0f;
    float layout_height = 0.0f;
    uint32_t line_count = 0;
};

class DWriteContext {
public:
    DWriteContext();
    ~DWriteContext();

    DWriteContext(const DWriteContext &) = delete;
    DWriteContext &operator=(const DWriteContext &) = delete;

    bool init();
    void shutdown();

    /* Thread-safe after init(): calls IDWriteFontFallback::MapCharacters. */
    FallbackMapResult map_characters(const std::u16string &utf16,
                                     uint32_t offset,
                                     const std::string &base_family,
                                     const std::string &locale,
                                     bool base_rtl) const;

    /* Resolve a family name directly to a local font file (used for .notdef fallback). */
    FallbackMapResult resolve_family(const std::string &family_name) const;

    /* Render a paragraph with DirectWrite + Direct2D (grayscale AA, natural metrics). */
    bool render_paragraph(const std::string &utf8_text,
                          const std::string &base_family,
                          const std::string &locale,
                          bool base_rtl,
                          float size_px,
                          float max_width_px,
                          int pad_px,
                          RgbaImage *out_img,
                          DWriteRenderMetrics *out_metrics) const;

    bool save_rgba_png(const std::string &utf8_path,
                       int width,
                       int height,
                       const uint8_t *rgba_pixels) const;

private:
    struct Impl;
    Impl *impl_ = nullptr;
};

std::u16string poc_utf8_to_utf16(const std::string &utf8, std::vector<size_t> *out_u16_to_u8_byte = nullptr);

#endif /* POC_T1_DWRITE_FALLBACK_H */
