/* PoC-T2: COLRv1 color emoji evaluation harness (T2-POC-T2, ADR-0005).
 * Compares Scheme A (FreeType COLRv1 paint-tree CPU rasterizer) vs Scheme B (DirectWrite/D2D1).
 * Experimental PoC code -- must not be referenced or copied by src/.
 * SPDX-License-Identifier: MIT */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>

#include "colrv1_dwrite.h"
#include "colrv1_ft.h"
#include "corpus.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_SFNT_NAMES_H
#include FT_TRUETYPE_IDS_H
#include <hb.h>
#include <hb-ot.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

struct ShapedEntry {
    std::string id;
    std::string category;
    std::vector<uint32_t> gids;
};

struct GlyphCompareResult {
    std::string id;
    std::string category;
    uint32_t gid = 0;
    int size_px = 0;
    bool ft_used_v1 = false;
    uint32_t dw_image_format = 0;
    uint32_t active_pixels = 0;
    double mae_active = 0.0;
    double rmse_active = 0.0;
    uint32_t max_diff = 0;
    uint32_t px_diff_gt4 = 0;
    uint32_t px_diff_gt16 = 0;
};

static std::string json_escape(const std::string &s)
{
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c >= 0x20 && c < 0x7f) out.push_back(static_cast<char>(c));
    }
    return out;
}

static std::string get_sfnt_version_string(FT_Face face)
{
    FT_UInt count = FT_Get_Sfnt_Name_Count(face);
    for (FT_UInt i = 0; i < count; ++i) {
        FT_SfntName name;
        if (FT_Get_Sfnt_Name(face, i, &name) == 0 && name.name_id == TT_NAME_ID_VERSION_STRING) {
            if (name.platform_id == TT_PLATFORM_MICROSOFT && name.encoding_id == TT_MS_ID_UNICODE_CS) {
                std::string out;
                for (FT_UInt j = 0; j + 1 < name.string_len; j += 2) {
                    uint16_t ch = static_cast<uint16_t>((name.string[j] << 8) | name.string[j + 1]);
                    if (ch >= 0x20 && ch < 0x7f) out.push_back(static_cast<char>(ch));
                }
                if (!out.empty()) return out;
            }
        }
    }
    return "unknown";
}

static const char *paint_format_name(int fmt)
{
    switch (fmt) {
    case FT_COLR_PAINTFORMAT_COLR_LAYERS:     return "COLR_LAYERS";
    case FT_COLR_PAINTFORMAT_SOLID:           return "SOLID";
    case FT_COLR_PAINTFORMAT_LINEAR_GRADIENT: return "LINEAR_GRADIENT";
    case FT_COLR_PAINTFORMAT_RADIAL_GRADIENT: return "RADIAL_GRADIENT";
    case FT_COLR_PAINTFORMAT_SWEEP_GRADIENT:  return "SWEEP_GRADIENT";
    case FT_COLR_PAINTFORMAT_GLYPH:           return "GLYPH";
    case FT_COLR_PAINTFORMAT_COLR_GLYPH:      return "COLR_GLYPH";
    case FT_COLR_PAINTFORMAT_TRANSFORM:       return "TRANSFORM";
    case FT_COLR_PAINTFORMAT_TRANSLATE:       return "TRANSLATE";
    case FT_COLR_PAINTFORMAT_SCALE:           return "SCALE";
    case FT_COLR_PAINTFORMAT_ROTATE:          return "ROTATE";
    case FT_COLR_PAINTFORMAT_SKEW:            return "SKEW";
    case FT_COLR_PAINTFORMAT_COMPOSITE:       return "COMPOSITE";
    default:                                  return "OTHER";
    }
}

static const char *composite_mode_name(int mode)
{
    static const char *kNames[FT_COLR_COMPOSITE_MAX] = {
        "CLEAR", "SRC", "DEST", "SRC_OVER", "DEST_OVER",
        "SRC_IN", "DEST_IN", "SRC_OUT", "DEST_OUT", "SRC_ATOP",
        "DEST_ATOP", "XOR", "PLUS", "SCREEN", "OVERLAY",
        "DARKEN", "LIGHTEN", "COLOR_DODGE", "COLOR_BURN", "HARD_LIGHT",
        "SOFT_LIGHT", "DIFFERENCE", "EXCLUSION", "MULTIPLY", "HSL_HUE",
        "HSL_SATURATION", "HSL_COLOR", "HSL_LUMINOSITY"
    };
    if (mode >= 0 && mode < FT_COLR_COMPOSITE_MAX) return kNames[mode];
    return "UNKNOWN";
}

static void compare_images(const PocRgbaImage &a, const PocRgbaImage &b, GlyphCompareResult &res)
{
    size_t n = static_cast<size_t>(a.width) * static_cast<size_t>(a.height);
    double sum_abs = 0.0;
    double sum_sq = 0.0;
    uint32_t active = 0;
    uint32_t max_d = 0;
    uint32_t gt4 = 0;
    uint32_t gt16 = 0;

    for (size_t i = 0; i < n; ++i) {
        uint8_t aa = a.pixels[i * 4 + 3];
        uint8_t ba = b.pixels[i * 4 + 3];
        if (aa == 0 && ba == 0) continue;
        active++;
        uint32_t px_max = 0;
        for (int c = 0; c < 4; ++c) {
            uint32_t d = static_cast<uint32_t>(std::abs(static_cast<int>(a.pixels[i * 4 + c]) -
                                                        static_cast<int>(b.pixels[i * 4 + c])));
            sum_abs += static_cast<double>(d);
            sum_sq += static_cast<double>(d * d);
            if (d > px_max) px_max = d;
        }
        if (px_max > max_d) max_d = px_max;
        if (px_max > 4u) gt4++;
        if (px_max > 16u) gt16++;
    }

    res.active_pixels = active;
    res.mae_active = active > 0 ? (sum_abs / (static_cast<double>(active) * 4.0)) : 0.0;
    res.rmse_active = active > 0 ? std::sqrt(sum_sq / (static_cast<double>(active) * 4.0)) : 0.0;
    res.max_diff = max_d;
    res.px_diff_gt4 = gt4;
    res.px_diff_gt16 = gt16;
}

static void blit_premul_over_bg(std::vector<uint8_t> &sheet,
                                int sheet_w,
                                int dst_x,
                                int dst_y,
                                const PocRgbaImage &img,
                                uint8_t bg_r,
                                uint8_t bg_g,
                                uint8_t bg_b)
{
    for (int y = 0; y < img.height; ++y) {
        for (int x = 0; x < img.width; ++x) {
            size_t si = (static_cast<size_t>(y) * static_cast<size_t>(img.width) + static_cast<size_t>(x)) * 4u;
            size_t di = (static_cast<size_t>(dst_y + y) * static_cast<size_t>(sheet_w) + static_cast<size_t>(dst_x + x)) * 4u;
            uint32_t sr = img.pixels[si + 0];
            uint32_t sg = img.pixels[si + 1];
            uint32_t sb = img.pixels[si + 2];
            uint32_t sa = img.pixels[si + 3];
            uint32_t inv_a = 255u - sa;
            sheet[di + 0] = static_cast<uint8_t>(std::min(255u, sr + (bg_r * inv_a + 127u) / 255u));
            sheet[di + 1] = static_cast<uint8_t>(std::min(255u, sg + (bg_g * inv_a + 127u) / 255u));
            sheet[di + 2] = static_cast<uint8_t>(std::min(255u, sb + (bg_b * inv_a + 127u) / 255u));
            sheet[di + 3] = 255u;
        }
    }
}

static void blit_diff_heatmap(std::vector<uint8_t> &sheet,
                              int sheet_w,
                              int dst_x,
                              int dst_y,
                              const PocRgbaImage &a,
                              const PocRgbaImage &b)
{
    for (int y = 0; y < a.height; ++y) {
        for (int x = 0; x < a.width; ++x) {
            size_t si = (static_cast<size_t>(y) * static_cast<size_t>(a.width) + static_cast<size_t>(x)) * 4u;
            size_t di = (static_cast<size_t>(dst_y + y) * static_cast<size_t>(sheet_w) + static_cast<size_t>(dst_x + x)) * 4u;
            int dr = std::abs(static_cast<int>(a.pixels[si + 0]) - static_cast<int>(b.pixels[si + 0]));
            int dg = std::abs(static_cast<int>(a.pixels[si + 1]) - static_cast<int>(b.pixels[si + 1]));
            int db = std::abs(static_cast<int>(a.pixels[si + 2]) - static_cast<int>(b.pixels[si + 2]));
            int da = std::abs(static_cast<int>(a.pixels[si + 3]) - static_cast<int>(b.pixels[si + 3]));
            int mx = std::max({dr, dg, db, da});
            if (mx == 0) {
                sheet[di + 0] = 24;
                sheet[di + 1] = 24;
                sheet[di + 2] = 28;
            } else {
                sheet[di + 0] = static_cast<uint8_t>(std::min(255, mx * 4));
                sheet[di + 1] = static_cast<uint8_t>(std::min(255, dg * 4));
                sheet[di + 2] = static_cast<uint8_t>(std::min(255, da * 4));
            }
            sheet[di + 3] = 255u;
        }
    }
}

static double median_of(std::vector<double> v)
{
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    size_t m = v.size() / 2;
    return (v.size() % 2 == 1) ? v[m] : 0.5 * (v[m - 1] + v[m]);
}

static void dump_paint_tree(FT_Face face, FT_OpaquePaint opaque, int depth)
{
    if (depth > 16) return;
    FT_COLR_Paint p;
    if (!FT_Get_Paint(face, opaque, &p)) return;
    for (int i = 0; i < depth; ++i) std::printf("  ");
    std::printf("%s", paint_format_name(p.format));
    if (p.format == FT_COLR_PAINTFORMAT_GLYPH) {
        std::printf(" gid=%u\n", p.u.glyph.glyphID);
        dump_paint_tree(face, p.u.glyph.paint, depth + 1);
    } else if (p.format == FT_COLR_PAINTFORMAT_COLR_LAYERS) {
        std::printf(" n=%u\n", p.u.colr_layers.layer_iterator.num_layers);
        FT_LayerIterator it = p.u.colr_layers.layer_iterator;
        FT_OpaquePaint layer;
        while (FT_Get_Paint_Layers(face, &it, &layer)) dump_paint_tree(face, layer, depth + 1);
    } else if (p.format == FT_COLR_PAINTFORMAT_TRANSFORM) {
        const auto &a = p.u.transform.affine;
        std::printf(" [%.4f %.4f %.2f; %.4f %.4f %.2f]\n",
                    a.xx / 65536.0, a.xy / 65536.0, a.dx / 65536.0,
                    a.yx / 65536.0, a.yy / 65536.0, a.dy / 65536.0);
        dump_paint_tree(face, p.u.transform.paint, depth + 1);
    } else if (p.format == FT_COLR_PAINTFORMAT_LINEAR_GRADIENT) {
        const auto &g = p.u.linear_gradient;
        std::printf(" p0=(%.1f,%.1f) p1=(%.1f,%.1f) p2=(%.1f,%.1f) ext=%d stops=%u\n",
                    g.p0.x / 65536.0, g.p0.y / 65536.0,
                    g.p1.x / 65536.0, g.p1.y / 65536.0,
                    g.p2.x / 65536.0, g.p2.y / 65536.0,
                    static_cast<int>(g.colorline.extend),
                    g.colorline.color_stop_iterator.num_color_stops);
        FT_ColorLine cl = g.colorline;
        FT_ColorStop st;
        while (FT_Get_Colorline_Stops(face, &st, &cl.color_stop_iterator)) {
            for (int i = 0; i <= depth; ++i) std::printf("  ");
            std::printf("stop off=%.4f pal=%u alpha=%.4f\n",
                        st.stop_offset / 65536.0, st.color.palette_index, st.color.alpha / 16384.0);
        }
    } else if (p.format == FT_COLR_PAINTFORMAT_RADIAL_GRADIENT) {
        const auto &g = p.u.radial_gradient;
        std::printf(" c0=(%.1f,%.1f) r0=%.1f c1=(%.1f,%.1f) r1=%.1f ext=%d stops=%u\n",
                    g.c0.x / 65536.0, g.c0.y / 65536.0, g.r0 / 65536.0,
                    g.c1.x / 65536.0, g.c1.y / 65536.0, g.r1 / 65536.0,
                    static_cast<int>(g.colorline.extend),
                    g.colorline.color_stop_iterator.num_color_stops);
        FT_ColorLine cl = g.colorline;
        FT_ColorStop st;
        while (FT_Get_Colorline_Stops(face, &st, &cl.color_stop_iterator)) {
            for (int i = 0; i <= depth; ++i) std::printf("  ");
            std::printf("stop off=%.4f pal=%u alpha=%.4f\n",
                        st.stop_offset / 65536.0, st.color.palette_index, st.color.alpha / 16384.0);
        }
    } else {
        std::printf("\n");
    }
}

int main(int argc, char **argv)
{
    std::string out_dir = "out/poc-t2";
    std::string font_path_utf8 = "C:/Windows/Fonts/seguiemj.ttf";
    std::string mode = "all";
    int dump_gid = -1;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg.rfind("--out=", 0) == 0) out_dir = arg.substr(6);
        else if (arg.rfind("--font=", 0) == 0) font_path_utf8 = arg.substr(7);
        else if (arg.rfind("--mode=", 0) == 0) mode = arg.substr(7);
        else if (arg.rfind("--dump-gid=", 0) == 0) dump_gid = std::atoi(arg.substr(11).c_str());
    }

    HRESULT com_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(com_hr)) {
        std::fprintf(stderr, "CoInitializeEx failed: 0x%08lx\n", static_cast<unsigned long>(com_hr));
        return 1;
    }

    fs::create_directories(out_dir);

    /* Load font bytes once for FreeType and HarfBuzz. */
    std::ifstream fin(font_path_utf8, std::ios::binary);
    if (!fin) {
        std::fprintf(stderr, "Failed to open font: %s\n", font_path_utf8.c_str());
        CoUninitialize();
        return 1;
    }
    std::vector<uint8_t> font_bytes((std::istreambuf_iterator<char>(fin)), std::istreambuf_iterator<char>());
    fin.close();

    FT_Library ft_lib = nullptr;
    FT_Face ft_face = nullptr;
    if (FT_Init_FreeType(&ft_lib) != 0 ||
        FT_New_Memory_Face(ft_lib, font_bytes.data(), static_cast<FT_Long>(font_bytes.size()), 0, &ft_face) != 0) {
        std::fprintf(stderr, "FreeType failed to load font\n");
        if (ft_lib) FT_Done_FreeType(ft_lib);
        CoUninitialize();
        return 1;
    }

    std::string font_version = get_sfnt_version_string(ft_face);
    std::printf("Loaded seguiemj.ttf: %zu bytes, version=\"%s\", glyphs=%ld, upem=%u\n",
                font_bytes.size(), font_version.c_str(), ft_face->num_glyphs, ft_face->units_per_EM);

    hb_blob_t *hb_blob = hb_blob_create(reinterpret_cast<const char *>(font_bytes.data()),
                                        static_cast<unsigned int>(font_bytes.size()),
                                        HB_MEMORY_MODE_READONLY, nullptr, nullptr);
    hb_face_t *hb_face = hb_face_create(hb_blob, 0);
    hb_font_t *hb_font = hb_font_create(hb_face);
    hb_ot_font_set_funcs(hb_font);

    int wlen = MultiByteToWideChar(CP_UTF8, 0, font_path_utf8.c_str(), -1, nullptr, 0);
    std::wstring wfont_path(static_cast<size_t>(wlen), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, font_path_utf8.c_str(), -1, &wfont_path[0], wlen);
    if (!wfont_path.empty() && wfont_path.back() == L'\0') wfont_path.pop_back();

    PocDwInfo dw_info;
    PocDwContext *dw = poc_dw_create(wfont_path, dw_info);
    if (!dw) {
        std::fprintf(stderr, "Failed to initialize DirectWrite/D2D1 context\n");
        return 1;
    }
    std::printf("DirectWrite info: factory8=%d, dc7=%d, paint_feature_level=%d (2=COLR_V1)\n",
                dw_info.has_factory8 ? 1 : 0, dw_info.has_dc7 ? 1 : 0, dw_info.paint_feature_level);

    if (dump_gid >= 0) {
        FT_Set_Pixel_Sizes(ft_face, 0, 64);
        FT_OpaquePaint root = {nullptr, 0};
        if (FT_Get_Color_Glyph_Paint(ft_face, static_cast<FT_UInt>(dump_gid), FT_COLOR_INCLUDE_ROOT_TRANSFORM, &root)) {
            dump_paint_tree(ft_face, root, 0);
        }
        return 0;
    }

    /* 1. Full-font COLRv1 audit */
    PocColrAuditStats audit;
    if (mode == "all" || mode == "audit" || mode == "compare") {
        poc_ft_audit_colr(ft_face, audit);
        std::printf("Audit: total=%u, colr_v1=%u, colr_v0_only=%u, clipbox=%u, max_depth=%u, max_layers=%u (gid=%u), max_stops=%u, non_src_over=%u, sweep=%u, skew=%u\n",
                    audit.total_glyphs, audit.colr_v1_glyphs, audit.colr_v0_only_glyphs, audit.clipbox_glyphs,
                    audit.max_depth, audit.max_layers_in_glyph, audit.max_layers_gid, audit.max_stops,
                    audit.non_src_over_glyphs, audit.sweep_glyphs, audit.skew_glyphs);

        std::ofstream af(out_dir + "/audit_seguiemj.json");
        af << "{\n"
           << "  \"font_file\": \"seguiemj.ttf\",\n"
           << "  \"font_bytes\": " << font_bytes.size() << ",\n"
           << "  \"font_version\": \"" << json_escape(font_version) << "\",\n"
           << "  \"upem\": " << ft_face->units_per_EM << ",\n"
           << "  \"dw_has_factory8\": " << (dw_info.has_factory8 ? "true" : "false") << ",\n"
           << "  \"dw_has_dc7\": " << (dw_info.has_dc7 ? "true" : "false") << ",\n"
           << "  \"dw_paint_feature_level\": " << dw_info.paint_feature_level << ",\n"
           << "  \"total_glyphs\": " << audit.total_glyphs << ",\n"
           << "  \"colr_v1_glyphs\": " << audit.colr_v1_glyphs << ",\n"
           << "  \"colr_v0_only_glyphs\": " << audit.colr_v0_only_glyphs << ",\n"
           << "  \"clipbox_glyphs\": " << audit.clipbox_glyphs << ",\n"
           << "  \"max_depth\": " << audit.max_depth << ",\n"
           << "  \"max_layers_in_glyph\": " << audit.max_layers_in_glyph << ",\n"
           << "  \"max_layers_gid\": " << audit.max_layers_gid << ",\n"
           << "  \"max_stops\": " << audit.max_stops << ",\n"
           << "  \"non_src_over_glyphs\": " << audit.non_src_over_glyphs << ",\n"
           << "  \"sweep_glyphs\": " << audit.sweep_glyphs << ",\n"
           << "  \"skew_glyphs\": " << audit.skew_glyphs << ",\n"
           << "  \"unsupported_format_count\": " << audit.unsupported_format_count << ",\n"
           << "  \"paint_formats\": {\n";
        bool first = true;
        for (int f = 0; f < FT_COLR_PAINT_FORMAT_MAX; ++f) {
            if (audit.format_counts[f] > 0) {
                if (!first) af << ",\n";
                first = false;
                af << "    \"" << paint_format_name(f) << "\": " << audit.format_counts[f];
            }
        }
        af << "\n  },\n  \"composite_modes\": {\n";
        first = true;
        for (int m = 0; m < FT_COLR_COMPOSITE_MAX; ++m) {
            if (audit.composite_mode_counts[m] > 0) {
                if (!first) af << ",\n";
                first = false;
                af << "    \"" << composite_mode_name(m) << "\": " << audit.composite_mode_counts[m];
            }
        }
        af << "\n  },\n  \"extend_modes\": {\n"
           << "    \"PAD\": " << audit.extend_counts[0] << ",\n"
           << "    \"REPEAT\": " << audit.extend_counts[1] << ",\n"
           << "    \"REFLECT\": " << audit.extend_counts[2] << "\n"
           << "  }\n}\n";
    }

    /* Shape the 48-emoji corpus via HarfBuzz hb-ot. */
    std::vector<ShapedEntry> shaped;
    std::vector<uint32_t> render_gids;
    std::vector<std::string> render_ids;
    std::vector<std::string> render_cats;

    hb_buffer_t *hbuf = hb_buffer_create();
    for (size_t i = 0; i < kPocEmojiCorpusCount; ++i) {
        hb_buffer_clear_contents(hbuf);
        hb_buffer_add_utf8(hbuf, kPocEmojiCorpus[i].utf8, -1, 0, -1);
        hb_buffer_guess_segment_properties(hbuf);
        hb_shape(hb_font, hbuf, nullptr, 0);
        unsigned int count = 0;
        hb_glyph_info_t *infos = hb_buffer_get_glyph_infos(hbuf, &count);
        ShapedEntry se;
        se.id = kPocEmojiCorpus[i].id;
        se.category = kPocEmojiCorpus[i].category;
        for (unsigned int g = 0; g < count; ++g) {
            se.gids.push_back(infos[g].codepoint);
        }
        if (!se.gids.empty()) {
            if (se.gids.size() > 1u) {
                std::printf("  note: \"%s\" (%s) shaped to %zu glyphs (first gid=%u)\n",
                            se.id.c_str(), se.category.c_str(), se.gids.size(), se.gids[0]);
            }
            render_gids.push_back(se.gids[0]);
            render_ids.push_back(se.id);
            render_cats.push_back(se.category);
        }
        shaped.push_back(std::move(se));
    }
    hb_buffer_destroy(hbuf);

    /* Append audit-discovered edge-case glyphs (non-SRC_OVER composite, sweep, skew, max-layers). */
    auto add_extra = [&](const std::string &prefix, const std::vector<uint32_t> &gids) {
        for (size_t i = 0; i < gids.size() && i < 2u; ++i) {
            render_gids.push_back(gids[i]);
            render_ids.push_back(prefix + "_" + std::to_string(gids[i]));
            render_cats.push_back("audit_" + prefix);
        }
    };
    add_extra("composite", audit.sample_composite_gids);
    add_extra("sweep", audit.sample_sweep_gids);
    add_extra("skew", audit.sample_skew_gids);
    if (audit.max_layers_gid != 0) {
        render_gids.push_back(audit.max_layers_gid);
        render_ids.push_back("max_layers_" + std::to_string(audit.max_layers_gid));
        render_cats.push_back("audit_max_layers");
    }

    const int sizes[3] = {32, 64, 128};

    /* 2. Side-by-side pixel comparison */
    if (mode == "all" || mode == "compare") {
        std::ofstream ccsv(out_dir + "/comparison_metrics.csv");
        ccsv << "size_px,id,category,gid,ft_used_v1,dw_image_format,active_pixels,mae_active,rmse_active,max_diff,px_diff_gt4,px_diff_gt16\n";

        std::ofstream cjson(out_dir + "/comparison_metrics.json");
        cjson << "{\n  \"sizes\": [\n";

        for (int si = 0; si < 3; ++si) {
            int sz = sizes[si];
            int cell = static_cast<int>(std::ceil(sz * 1.5));
            float base_x = std::floor(static_cast<float>(cell) * 0.12f);
            float base_y = std::floor(static_cast<float>(cell) * 0.84f);

            int cols = 8;
            int rows = static_cast<int>((render_gids.size() + static_cast<size_t>(cols) - 1u) / static_cast<size_t>(cols));
            int panel_w = cols * cell;
            int panel_h = rows * cell;
            int gap = 8;
            int sheet_w = panel_w * 3 + gap * 2;
            int sheet_h = panel_h;
            std::vector<uint8_t> sheet(static_cast<size_t>(sheet_w) * static_cast<size_t>(sheet_h) * 4u, 220u);
            for (size_t p = 0; p < sheet.size(); p += 4) sheet[p + 3] = 255u;

            double sum_mae = 0.0;
            double max_mae = 0.0;
            uint32_t worst_max_diff = 0;
            uint64_t total_active = 0;
            uint64_t total_gt4 = 0;
            uint64_t total_gt16 = 0;
            uint32_t v1_count = 0;
            uint32_t dw_paint_tree_count = 0;

            for (size_t i = 0; i < render_gids.size(); ++i) {
                PocRgbaImage img_ft, img_dw;
                bool used_v1 = false;
                uint32_t dw_fmt = 0;
                poc_ft_render_color_glyph(ft_lib, ft_face, render_gids[i], static_cast<float>(sz),
                                          cell, cell, base_x, base_y, img_ft, &used_v1);
                poc_dw_render_color_glyph(dw, render_gids[i], static_cast<float>(sz),
                                          cell, cell, base_x, base_y, img_dw, &dw_fmt);

                GlyphCompareResult r;
                r.id = render_ids[i];
                r.category = render_cats[i];
                r.gid = render_gids[i];
                r.size_px = sz;
                r.ft_used_v1 = used_v1;
                r.dw_image_format = dw_fmt;
                compare_images(img_ft, img_dw, r);

                if (used_v1) v1_count++;
                if ((dw_fmt & 0x100u) != 0u) dw_paint_tree_count++; /* DWRITE_GLYPH_IMAGE_FORMATS_COLR_PAINT_TREE = 0x100 */
                sum_mae += r.mae_active;
                if (r.mae_active > max_mae) max_mae = r.mae_active;
                if (r.max_diff > worst_max_diff) worst_max_diff = r.max_diff;
                total_active += r.active_pixels;
                total_gt4 += r.px_diff_gt4;
                total_gt16 += r.px_diff_gt16;

                ccsv << sz << "," << r.id << "," << r.category << "," << r.gid << ","
                     << (r.ft_used_v1 ? 1 : 0) << "," << r.dw_image_format << ","
                     << r.active_pixels << "," << std::fixed << std::setprecision(4) << r.mae_active << ","
                     << r.rmse_active << "," << r.max_diff << "," << r.px_diff_gt4 << "," << r.px_diff_gt16 << "\n";

                int col = static_cast<int>(i) % cols;
                int row = static_cast<int>(i) / cols;
                blit_premul_over_bg(sheet, sheet_w, col * cell, row * cell, img_ft, 244, 244, 246);
                blit_premul_over_bg(sheet, sheet_w, panel_w + gap + col * cell, row * cell, img_dw, 244, 244, 246);
                blit_diff_heatmap(sheet, sheet_w, (panel_w + gap) * 2 + col * cell, row * cell, img_ft, img_dw);
            }

            std::string png_path = out_dir + "/cmp_colrv1_" + std::to_string(sz) + "px.png";
            poc_save_rgba_png(png_path, sheet_w, sheet_h, sheet.data());

            double mean_mae = render_gids.empty() ? 0.0 : (sum_mae / static_cast<double>(render_gids.size()));
            double pct_gt4 = total_active > 0 ? (100.0 * static_cast<double>(total_gt4) / static_cast<double>(total_active)) : 0.0;
            double pct_gt16 = total_active > 0 ? (100.0 * static_cast<double>(total_gt16) / static_cast<double>(total_active)) : 0.0;

            std::printf("Compare %dpx (%zu glyphs, ft_v1=%u, dw_paint_tree=%u): mean_MAE=%.3f/255, max_MAE=%.3f/255, >4=%.2f%%, >16=%.2f%%\n",
                        sz, render_gids.size(), v1_count, dw_paint_tree_count, mean_mae, max_mae, pct_gt4, pct_gt16);

            if (si > 0) cjson << ",\n";
            cjson << "    {\n"
                  << "      \"size_px\": " << sz << ",\n"
                  << "      \"glyph_count\": " << render_gids.size() << ",\n"
                  << "      \"ft_v1_count\": " << v1_count << ",\n"
                  << "      \"dw_paint_tree_count\": " << dw_paint_tree_count << ",\n"
                  << "      \"mean_mae_active\": " << std::fixed << std::setprecision(4) << mean_mae << ",\n"
                  << "      \"max_mae_active\": " << max_mae << ",\n"
                  << "      \"worst_max_diff\": " << worst_max_diff << ",\n"
                  << "      \"total_active_pixels\": " << total_active << ",\n"
                  << "      \"pct_active_gt4\": " << pct_gt4 << ",\n"
                  << "      \"pct_active_gt16\": " << pct_gt16 << "\n"
                  << "    }";
        }
        cjson << "\n  ]\n}\n";
    }

    /* 3. Performance benchmarks */
    if (mode == "all" || mode == "bench") {
        std::ofstream pcsv(out_dir + "/perf_summary.csv");
        pcsv << "size_px,glyph_count,ft_cpu_total_ms,ft_cpu_per_glyph_us,dw_per_glyph_total_ms,dw_per_glyph_us,dw_batch_total_ms,dw_batch_per_glyph_us\n";

        std::ofstream pjson(out_dir + "/perf_summary.json");
        pjson << "{\n  \"rounds\": 5,\n  \"sizes\": [\n";

        using Clock = std::chrono::steady_clock;
        const int kRounds = 5;

        for (int si = 0; si < 3; ++si) {
            int sz = sizes[si];
            int cell = static_cast<int>(std::ceil(sz * 1.5));
            float base_x = std::floor(static_cast<float>(cell) * 0.12f);
            float base_y = std::floor(static_cast<float>(cell) * 0.84f);

            /* Warmup */
            PocRgbaImage tmp;
            poc_ft_render_color_glyph(ft_lib, ft_face, render_gids[0], static_cast<float>(sz), cell, cell, base_x, base_y, tmp);
            poc_dw_render_color_glyph(dw, render_gids[0], static_cast<float>(sz), cell, cell, base_x, base_y, tmp);

            std::vector<double> ft_ms, dw_single_ms, dw_batch_ms;
            for (int r = 0; r < kRounds; ++r) {
                auto t0 = Clock::now();
                for (uint32_t gid : render_gids) {
                    poc_ft_render_color_glyph(ft_lib, ft_face, gid, static_cast<float>(sz), cell, cell, base_x, base_y, tmp);
                }
                auto t1 = Clock::now();
                ft_ms.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());

                auto t2 = Clock::now();
                for (uint32_t gid : render_gids) {
                    poc_dw_render_color_glyph(dw, gid, static_cast<float>(sz), cell, cell, base_x, base_y, tmp);
                }
                auto t3 = Clock::now();
                dw_single_ms.push_back(std::chrono::duration<double, std::milli>(t3 - t2).count());

                auto t4 = Clock::now();
                poc_dw_render_batch_atlas(dw, render_gids, static_cast<float>(sz), cell, cell, 8, base_x, base_y, tmp);
                auto t5 = Clock::now();
                dw_batch_ms.push_back(std::chrono::duration<double, std::milli>(t5 - t4).count());
            }

            double m_ft = median_of(ft_ms);
            double m_dw1 = median_of(dw_single_ms);
            double m_dwb = median_of(dw_batch_ms);
            double n = static_cast<double>(render_gids.size());

            std::printf("Bench %dpx (%zu glyphs): FT_CPU=%.2f ms (%.1f us/glyph), DW_single=%.2f ms (%.1f us/glyph), DW_batch=%.2f ms (%.1f us/glyph)\n",
                        sz, render_gids.size(), m_ft, m_ft * 1000.0 / n, m_dw1, m_dw1 * 1000.0 / n, m_dwb, m_dwb * 1000.0 / n);

            pcsv << sz << "," << render_gids.size() << "," << std::fixed << std::setprecision(3)
                 << m_ft << "," << (m_ft * 1000.0 / n) << ","
                 << m_dw1 << "," << (m_dw1 * 1000.0 / n) << ","
                 << m_dwb << "," << (m_dwb * 1000.0 / n) << "\n";

            if (si > 0) pjson << ",\n";
            pjson << "    {\n"
                  << "      \"size_px\": " << sz << ",\n"
                  << "      \"glyph_count\": " << render_gids.size() << ",\n"
                  << "      \"ft_cpu_total_ms\": " << m_ft << ",\n"
                  << "      \"ft_cpu_per_glyph_us\": " << (m_ft * 1000.0 / n) << ",\n"
                  << "      \"dw_per_glyph_total_ms\": " << m_dw1 << ",\n"
                  << "      \"dw_per_glyph_us\": " << (m_dw1 * 1000.0 / n) << ",\n"
                  << "      \"dw_batch_total_ms\": " << m_dwb << ",\n"
                  << "      \"dw_batch_per_glyph_us\": " << (m_dwb * 1000.0 / n) << "\n"
                  << "    }";
        }
        pjson << "\n  ]\n}\n";
    }

    poc_dw_destroy(dw);
    hb_font_destroy(hb_font);
    hb_face_destroy(hb_face);
    hb_blob_destroy(hb_blob);
    FT_Done_Face(ft_face);
    FT_Done_FreeType(ft_lib);
    CoUninitialize();
    return 0;
}
