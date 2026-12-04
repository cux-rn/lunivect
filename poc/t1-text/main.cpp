/* PoC-T1: Main driver for multi-script rendering comparison, performance benchmarks,
 * hb-ot vs hb-ft comparison, multi-threaded layout stress test, and cluster/caret mapping.
 * Experimental PoC code -- must not be referenced or copied by src/.
 * SPDX-License-Identifier: MIT */

#include "corpus.h"
#include "dwrite_fallback.h"
#include "text_pipeline.h"

#pragma warning(push, 0)
#include <hb-ot.h>
#include <graphemebreak.h>
#pragma warning(pop)

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <numeric>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace {

std::string json_escape(const std::string &s)
{
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20u) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                out += buf;
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    return out;
}

/* Strip any non-system directory prefixes so reports never contain personal paths (AGENTS §7). */
std::string sanitize_font_path(const std::string &path)
{
    size_t pos = path.find_last_of("\\/");
    std::string fname = (pos == std::string::npos) ? path : path.substr(pos + 1);
    return "C:/Windows/Fonts/" + fname;
}

double percentile(std::vector<double> v, double p)
{
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    double idx = (p / 100.0) * static_cast<double>(v.size() - 1);
    size_t lo = static_cast<size_t>(std::floor(idx));
    size_t hi = std::min(v.size() - 1, lo + 1);
    double frac = idx - static_cast<double>(lo);
    return v[lo] * (1.0 - frac) + v[hi] * frac;
}

double mean_of(const std::vector<double> &v)
{
    if (v.empty()) return 0.0;
    double sum = std::accumulate(v.begin(), v.end(), 0.0);
    return sum / static_cast<double>(v.size());
}

/* ============================================================================
 * Mode 1: Multi-script side-by-side rendering comparison (Question 1)
 * ============================================================================ */
int run_render(const std::string &out_dir)
{
    fs::create_directories(out_dir);
    DWriteContext dw;
    if (!dw.init()) {
        std::fprintf(stderr, "poc_t1_text: DWriteContext init failed\n");
        return 1;
    }

    SharedFontStore store;
    ThreadTextContext ctx(&dw, &store);
    if (!ctx.init()) {
        std::fprintf(stderr, "poc_t1_text: ThreadTextContext init failed\n");
        return 1;
    }

    std::map<std::string, std::vector<RgbaImage>> group_rows;
    std::vector<std::string> group_order;

    std::ofstream jf(out_dir + "/render_summary.json", std::ios::binary);
    jf << "{\n  \"paragraphs\": [\n";

    for (size_t i = 0; i < kCorpusCount; i++) {
        const CorpusItem &item = kCorpus[i];
        LayoutOptions opt;
        opt.base_family = item.base_family;
        opt.lang = item.lang;
        opt.base_rtl = item.base_rtl != 0;
        opt.size_px = item.size_px;
        opt.max_width_px = item.max_width_px;
        opt.hb_mode = HbFontMode::HbOt;
        opt.use_fallback_cache = false;
        opt.light_hinting = false;
        opt.subpixel_q4 = true;

        LayoutResult lr{};
        RgbaImage poc_img;
        ctx.layout_paragraph(item.text, opt, &lr);
        ctx.rasterize_layout(lr, opt, 10, &poc_img, &lr);

        RgbaImage dw_img;
        DWriteRenderMetrics dwm{};
        dw.render_paragraph(item.text, item.base_family, item.lang,
                            item.base_rtl != 0, item.size_px, item.max_width_px,
                            10, &dw_img, &dwm);

        RgbaImage pair = poc_compose_side_by_side(poc_img, dw_img, 14);
        if (group_rows.find(item.group) == group_rows.end()) {
            group_order.push_back(item.group);
        }
        group_rows[item.group].push_back(std::move(pair));

        size_t total_glyphs = 0;
        for (const auto &ln : lr.lines) total_glyphs += ln.glyphs.size();

        jf << "    {\n"
           << "      \"id\": \"" << item.id << "\",\n"
           << "      \"group\": \"" << item.group << "\",\n"
           << "      \"lang\": \"" << item.lang << "\",\n"
           << "      \"poc_lines\": " << lr.lines.size() << ",\n"
           << "      \"dw_lines\": " << dwm.line_count << ",\n"
           << "      \"poc_width\": " << std::fixed << std::setprecision(2) << lr.total_width << ",\n"
           << "      \"dw_width\": " << dwm.layout_width << ",\n"
           << "      \"poc_height\": " << lr.total_height << ",\n"
           << "      \"dw_height\": " << dwm.layout_height << ",\n"
           << "      \"glyph_count\": " << total_glyphs << ",\n"
           << "      \"missing_glyph_runs\": " << lr.missing_glyph_runs << ",\n"
           << "      \"fonts\": [";
        for (size_t fi = 0; fi < lr.used_font_ids.size(); fi++) {
            FontMetadata fm{};
            store.get_metadata(lr.used_font_ids[fi], &fm);
            jf << "\"" << json_escape(fm.family_name) << " (" << json_escape(sanitize_font_path(fm.path_utf8)) << "#" << fm.face_index << ")\"";
            if (fi + 1 < lr.used_font_ids.size()) jf << ", ";
        }
        jf << "]\n    }" << (i + 1 < kCorpusCount ? "," : "") << "\n";
    }

    jf << "  ],\n  \"loaded_fonts\": [\n";
    auto all_fonts = store.list_all_fonts();
    for (size_t i = 0; i < all_fonts.size(); i++) {
        const auto &fm = all_fonts[i];
        jf << "    {\"id\": " << fm.font_id
           << ", \"family\": \"" << json_escape(fm.family_name)
           << "\", \"file\": \"" << json_escape(sanitize_font_path(fm.path_utf8))
           << "\", \"face_index\": " << fm.face_index
           << ", \"version\": \"" << json_escape(fm.version_string)
           << "\", \"postscript\": \"" << json_escape(fm.postscript_name)
           << "\"}" << (i + 1 < all_fonts.size() ? "," : "") << "\n";
    }
    jf << "  ]\n}\n";
    jf.close();

    /* Save per-group side-by-side PNG sheets with a clear DirectWrite header bar. */
    for (const auto &g : group_order) {
        std::vector<RgbaImage> sheet_rows;
        RgbaImage hdr;
        DWriteRenderMetrics hm{};
        std::string hdr_text = g + "  |  LEFT: Lunivect PoC (FT+HB+SB+unibreak)  |  RIGHT: DirectWrite Native";
        dw.render_paragraph(hdr_text, "Segoe UI", "en-US", false, 14.0f, 780.0f, 6, &hdr, &hm);
        sheet_rows.push_back(std::move(hdr));
        for (auto &r : group_rows[g]) {
            sheet_rows.push_back(std::move(r));
        }
        RgbaImage stacked = poc_stack_vertical(sheet_rows, 6);
        std::string fname = out_dir + "/cmp_" + g + ".png";
        if (!dw.save_rgba_png(fname, stacked.width, stacked.height, stacked.pixels.data())) {
            std::fprintf(stderr, "poc_t1_text: failed to save %s\n", fname.c_str());
            return 1;
        }
    }

    std::printf("render: generated %zu comparison sheets and %zu loaded fonts in %s\n",
                group_order.size(), all_fonts.size(), out_dir.c_str());
    return 0;
}

/* ============================================================================
 * Mode 2: Performance benchmarks (Question 3)
 * ============================================================================ */
int run_perf(const std::string &out_dir)
{
    fs::create_directories(out_dir);
    DWriteContext dw;
    if (!dw.init()) return 1;
    SharedFontStore store;
    ThreadTextContext ctx(&dw, &store);
    if (!ctx.init()) return 1;

    /* Warm up DirectWrite system font store & file loads so file I/O does not skew warm stage timings,
     * while separately measuring true cold glyph rasterization spikes! */
    constexpr size_t kMainCorpus = 36; /* 12 scripts x 3 paragraphs */
    for (size_t i = 0; i < kMainCorpus; i++) {
        LayoutOptions opt;
        opt.base_family = kCorpus[i].base_family;
        opt.lang = kCorpus[i].lang;
        opt.base_rtl = kCorpus[i].base_rtl != 0;
        opt.size_px = kCorpus[i].size_px;
        opt.max_width_px = kCorpus[i].max_width_px;
        LayoutResult lr{};
        ctx.layout_paragraph(kCorpus[i].text, opt, &lr);
    }

    /* Part A: Per-paragraph stage breakdown (warm fonts, 100 iterations per paragraph, cache OFF vs ON). */
    constexpr int kIters = 100;
    std::ofstream csv(out_dir + "/perf_stages.csv", std::ios::binary);
    csv << "id,group,bytes,glyphs,lines,bidi_med_us,script_med_us,fallback_med_us,shape_med_us,lb_reorder_med_us,raster_warm_med_us,layout_total_med_us,layout_total_p95_us\n";

    std::ofstream jf(out_dir + "/perf_summary.json", std::ios::binary);
    jf << "{\n  \"stage_breakdown_iterations\": " << kIters << ",\n  \"paragraphs\": [\n";

    double gallery_page_layout_nocache_us = 0.0;
    double gallery_page_total_warm_us = 0.0;

    /* Pre-warm atlas once for warm raster/composite measurement. */
    for (size_t i = 0; i < kMainCorpus; i++) {
        LayoutOptions opt;
        opt.base_family = kCorpus[i].base_family;
        opt.lang = kCorpus[i].lang;
        opt.base_rtl = kCorpus[i].base_rtl != 0;
        opt.size_px = kCorpus[i].size_px;
        opt.max_width_px = kCorpus[i].max_width_px;
        LayoutResult lr{};
        RgbaImage img;
        ctx.layout_paragraph(kCorpus[i].text, opt, &lr);
        ctx.rasterize_layout(lr, opt, 4, &img, &lr);
    }

    for (size_t i = 0; i < kMainCorpus; i++) {
        const CorpusItem &item = kCorpus[i];
        LayoutOptions opt;
        opt.base_family = item.base_family;
        opt.lang = item.lang;
        opt.base_rtl = item.base_rtl != 0;
        opt.size_px = item.size_px;
        opt.max_width_px = item.max_width_px;
        opt.use_shaping_cache = false;
        opt.use_fallback_cache = false;

        std::vector<double> v_bidi, v_script, v_fb, v_shape, v_lb, v_rast, v_tot;
        v_bidi.reserve(kIters); v_script.reserve(kIters); v_fb.reserve(kIters);
        v_shape.reserve(kIters); v_lb.reserve(kIters); v_rast.reserve(kIters); v_tot.reserve(kIters);

        size_t glyphs = 0, lines = 0;
        RgbaImage img;
        for (int it = 0; it < kIters; it++) {
            LayoutResult lr{};
            ctx.layout_paragraph(item.text, opt, &lr);
            double layout_only = lr.timings.total_us;
            ctx.rasterize_layout(lr, opt, 4, &img, &lr);
            v_bidi.push_back(lr.timings.paragraph_bidi_us);
            v_script.push_back(lr.timings.script_us);
            v_fb.push_back(lr.timings.fallback_us);
            v_shape.push_back(lr.timings.shaping_us);
            v_lb.push_back(lr.timings.linebreak_reorder_us);
            v_rast.push_back(lr.timings.raster_composite_us);
            v_tot.push_back(layout_only);
            if (it == 0) {
                lines = lr.lines.size();
                for (const auto &ln : lr.lines) glyphs += ln.glyphs.size();
            }
        }

        double m_bidi = percentile(v_bidi, 50.0);
        double m_scr = percentile(v_script, 50.0);
        double m_fb = percentile(v_fb, 50.0);
        double m_shp = percentile(v_shape, 50.0);
        double m_lb = percentile(v_lb, 50.0);
        double m_rst = percentile(v_rast, 50.0);
        double m_tot = percentile(v_tot, 50.0);
        double p95_tot = percentile(v_tot, 95.0);

        gallery_page_layout_nocache_us += m_tot;
        gallery_page_total_warm_us += (m_tot + m_rst);

        csv << item.id << "," << item.group << "," << std::strlen(item.text) << ","
            << glyphs << "," << lines << ","
            << std::fixed << std::setprecision(2)
            << m_bidi << "," << m_scr << "," << m_fb << "," << m_shp << ","
            << m_lb << "," << m_rst << "," << m_tot << "," << p95_tot << "\n";

        jf << "    {\"id\": \"" << item.id << "\", \"group\": \"" << item.group
           << "\", \"glyphs\": " << glyphs << ", \"lines\": " << lines
           << ", \"bidi_us\": " << std::fixed << std::setprecision(2) << m_bidi
           << ", \"script_us\": " << m_scr
           << ", \"fallback_us\": " << m_fb
           << ", \"shaping_us\": " << m_shp
           << ", \"linebreak_reorder_us\": " << m_lb
           << ", \"raster_warm_us\": " << m_rst
           << ", \"layout_total_med_us\": " << m_tot
           << ", \"layout_total_p95_us\": " << p95_tot
           << "}" << (i + 1 < kMainCorpus ? "," : "") << "\n";
    }
    csv.close();
    /* Measure 36-para layout WITH per-codepoint fallback cache enabled (Text §8). */
    ctx.clear_fallback_cache();
    for (size_t i = 0; i < kMainCorpus; i++) {
        LayoutOptions opt;
        opt.base_family = kCorpus[i].base_family;
        opt.lang = kCorpus[i].lang;
        opt.base_rtl = kCorpus[i].base_rtl != 0;
        opt.size_px = kCorpus[i].size_px;
        opt.max_width_px = kCorpus[i].max_width_px;
        opt.use_fallback_cache = true;
        LayoutResult lr{};
        ctx.layout_paragraph(kCorpus[i].text, opt, &lr);
    }
    std::vector<double> v_fb_cached_36;
    v_fb_cached_36.reserve(kIters);
    for (int it = 0; it < kIters; it++) {
        double sum_us = 0.0;
        for (size_t i = 0; i < kMainCorpus; i++) {
            LayoutOptions opt;
            opt.base_family = kCorpus[i].base_family;
            opt.lang = kCorpus[i].lang;
            opt.base_rtl = kCorpus[i].base_rtl != 0;
            opt.size_px = kCorpus[i].size_px;
            opt.max_width_px = kCorpus[i].max_width_px;
            opt.use_fallback_cache = true;
            opt.use_shaping_cache = false;
            LayoutResult lr{};
            ctx.layout_paragraph(kCorpus[i].text, opt, &lr);
            sum_us += lr.timings.total_us;
        }
        v_fb_cached_36.push_back(sum_us);
    }
    double gallery_36_fb_cached_ms = percentile(v_fb_cached_36, 50.0) / 1000.0;

    jf << "  ],\n";
    jf << "  \"gallery_36_para_layout_nocache_ms\": " << (gallery_page_layout_nocache_us / 1000.0) << ",\n";
    jf << "  \"gallery_36_para_layout_fb_cached_ms\": " << gallery_36_fb_cached_ms << ",\n";
    jf << "  \"gallery_36_para_total_warm_ms\": " << (gallery_page_total_warm_us / 1000.0) << ",\n";

    /* Part B: Shaping cache hit rate simulations. */
    /* Scenario 1: Gallery UI 60 frames (36 paragraphs, 3 paragraphs change text every 5 frames). */
    auto run_gallery_sim = [&](bool enable_cache, double *out_avg_frame_us, uint64_t *hits, uint64_t *misses) {
        ctx.clear_shaping_cache();
        double t0 = poc_now_us();
        for (int frame = 0; frame < 60; frame++) {
            for (size_t i = 0; i < kMainCorpus; i++) {
                std::string txt = kCorpus[i].text;
                if (i < 3) {
                    txt += " [frame=" + std::to_string(frame / 5) + "]";
                }
                LayoutOptions opt;
                opt.base_family = kCorpus[i].base_family;
                opt.lang = kCorpus[i].lang;
                opt.base_rtl = kCorpus[i].base_rtl != 0;
                opt.size_px = kCorpus[i].size_px;
                opt.max_width_px = kCorpus[i].max_width_px;
                opt.use_shaping_cache = enable_cache;
                LayoutResult lr{};
                ctx.layout_paragraph(txt, opt, &lr);
            }
        }
        *out_avg_frame_us = (poc_now_us() - t0) / 60.0;
        *hits = ctx.total_shaping_cache_hits();
        *misses = ctx.total_shaping_cache_misses();
    };

    double gal_nocache_us = 0.0, gal_cache_us = 0.0;
    uint64_t gal_h0 = 0, gal_m0 = 0, gal_h1 = 0, gal_m1 = 0;
    run_gallery_sim(false, &gal_nocache_us, &gal_h0, &gal_m0);
    run_gallery_sim(true, &gal_cache_us, &gal_h1, &gal_m1);

    /* Scenario 2: Code editor scrolling (200 frames, viewport 40 lines, scrolls by 2 lines/frame). */
    std::vector<std::string> code_lines(500);
    for (size_t i = 0; i < code_lines.size(); i++) {
        char buf[160];
        std::snprintf(buf, sizeof(buf),
                      "LnvResult lnv_text_layout_step_%03zu(LnvTextEngine *eng, size_t offset) { return LNV_OK; /* line %zu */ }",
                      i % 32, i);
        code_lines[i] = buf;
    }

    auto run_scroll_sim = [&](bool enable_cache, double *out_avg_frame_us, uint64_t *hits, uint64_t *misses) {
        ctx.clear_shaping_cache();
        double t0 = poc_now_us();
        for (int frame = 0; frame < 200; frame++) {
            size_t top = static_cast<size_t>(frame * 2);
            for (size_t row = 0; row < 40; row++) {
                LayoutOptions opt;
                opt.base_family = "Consolas";
                opt.lang = "en-US";
                opt.size_px = 14.0f;
                opt.max_width_px = 900.0f;
                opt.use_shaping_cache = enable_cache;
                LayoutResult lr{};
                ctx.layout_paragraph(code_lines[(top + row) % code_lines.size()], opt, &lr);
            }
        }
        *out_avg_frame_us = (poc_now_us() - t0) / 200.0;
        *hits = ctx.total_shaping_cache_hits();
        *misses = ctx.total_shaping_cache_misses();
    };

    double scr_nocache_us = 0.0, scr_cache_us = 0.0;
    uint64_t scr_h0 = 0, scr_m0 = 0, scr_h1 = 0, scr_m1 = 0;
    run_scroll_sim(false, &scr_nocache_us, &scr_h0, &scr_m0);
    run_scroll_sim(true, &scr_cache_us, &scr_h1, &scr_m1);

    jf << "  \"shaping_cache\": {\n"
       << "    \"gallery_60f_nocache_avg_ms\": " << (gal_nocache_us / 1000.0) << ",\n"
       << "    \"gallery_60f_cache_avg_ms\": " << (gal_cache_us / 1000.0) << ",\n"
       << "    \"gallery_60f_hits\": " << gal_h1 << ",\n"
       << "    \"gallery_60f_misses\": " << gal_m1 << ",\n"
       << "    \"gallery_60f_hit_rate_pct\": "
       << (gal_h1 + gal_m1 ? 100.0 * static_cast<double>(gal_h1) / static_cast<double>(gal_h1 + gal_m1) : 0.0) << ",\n"
       << "    \"code_scroll_200f_nocache_avg_ms\": " << (scr_nocache_us / 1000.0) << ",\n"
       << "    \"code_scroll_200f_cache_avg_ms\": " << (scr_cache_us / 1000.0) << ",\n"
       << "    \"code_scroll_200f_hits\": " << scr_h1 << ",\n"
       << "    \"code_scroll_200f_misses\": " << scr_m1 << ",\n"
       << "    \"code_scroll_200f_hit_rate_pct\": "
       << (scr_h1 + scr_m1 ? 100.0 * static_cast<double>(scr_h1) / static_cast<double>(scr_h1 + scr_m1) : 0.0) << "\n"
       << "  },\n";

    /* Part C: Cold glyph rasterization spike measurement across scripts and sizes. */
    struct SpikeProbe {
        const char *label;
        const char *group_filter; /* nullptr = all 36 */
        float size_px;
    };
    const SpikeProbe probes[] = {
        {"All36_20px_cold", nullptr, 20.0f},
        {"Latin_16px_cold", "Latin", 16.0f},
        {"Latin_48px_cold", "Latin", 48.0f},
        {"zhHans_16px_cold", "zh-Hans", 16.0f},
        {"zhHans_48px_cold", "zh-Hans", 48.0f},
        {"Arabic_20px_cold", "Arabic", 20.0f},
        {"Devanagari_20px_cold", "Devanagari", 20.0f},
        {"Thai_20px_cold", "Thai", 20.0f}
    };

    jf << "  \"cold_raster_spikes\": [\n";
    for (size_t pi = 0; pi < sizeof(probes) / sizeof(probes[0]); pi++) {
        ctx.clear_atlas();
        std::vector<double> glyph_times;
        double burst_total_us = 0.0;
        RgbaImage img;
        for (size_t i = 0; i < kMainCorpus; i++) {
            if (probes[pi].group_filter && std::strcmp(kCorpus[i].group, probes[pi].group_filter) != 0) {
                continue;
            }
            LayoutOptions opt;
            opt.base_family = kCorpus[i].base_family;
            opt.lang = kCorpus[i].lang;
            opt.base_rtl = kCorpus[i].base_rtl != 0;
            opt.size_px = probes[pi].size_px;
            opt.max_width_px = kCorpus[i].max_width_px;
            LayoutResult lr{};
            ctx.layout_paragraph(kCorpus[i].text, opt, &lr);
            ctx.rasterize_layout(lr, opt, 4, &img, &lr);
            burst_total_us += lr.timings.raster_composite_us;
            glyph_times.insert(glyph_times.end(), lr.cold_glyph_raster_us.begin(), lr.cold_glyph_raster_us.end());
        }
        double g_med = percentile(glyph_times, 50.0);
        double g_p95 = percentile(glyph_times, 95.0);
        double g_p99 = percentile(glyph_times, 99.0);
        double g_max = glyph_times.empty() ? 0.0 : *std::max_element(glyph_times.begin(), glyph_times.end());
        double g_mean = mean_of(glyph_times);

        jf << "    {\"label\": \"" << probes[pi].label
           << "\", \"cold_glyphs\": " << glyph_times.size()
           << ", \"burst_total_ms\": " << (burst_total_us / 1000.0)
           << ", \"per_glyph_mean_us\": " << g_mean
           << ", \"per_glyph_med_us\": " << g_med
           << ", \"per_glyph_p95_us\": " << g_p95
           << ", \"per_glyph_p99_us\": " << g_p99
           << ", \"per_glyph_max_us\": " << g_max
           << ", \"atlas_pages\": " << ctx.atlas_page_count()
           << "}" << (pi + 1 < sizeof(probes) / sizeof(probes[0]) ? "," : "") << "\n";
    }
    jf << "  ]\n}\n";
    jf.close();

    std::printf("perf: 36-para layout(no-cache)=%.2f ms, warm-total=%.2f ms; gallery cache hit=%.1f%%, scroll cache hit=%.1f%%\n",
                gallery_page_layout_nocache_us / 1000.0,
                gallery_page_total_warm_us / 1000.0,
                gal_h1 + gal_m1 ? 100.0 * static_cast<double>(gal_h1) / static_cast<double>(gal_h1 + gal_m1) : 0.0,
                scr_h1 + scr_m1 ? 100.0 * static_cast<double>(scr_h1) / static_cast<double>(scr_h1 + scr_m1) : 0.0);
    return 0;
}

/* ============================================================================
 * Mode 3: HarfBuzz font functions comparison: hb-ot vs hb-ft (Question 4)
 * ============================================================================ */
int run_hb_funcs(const std::string &out_dir)
{
    fs::create_directories(out_dir);
    DWriteContext dw;
    if (!dw.init()) return 1;
    SharedFontStore store;
    ThreadTextContext ctx(&dw, &store);
    if (!ctx.init()) return 1;

    constexpr size_t kMainCorpus = 36;
    constexpr int kBenchIters = 200;

    size_t total_glyphs = 0;
    size_t gid_diff_unhinted = 0, cluster_diff_unhinted = 0, pos_diff_unhinted = 0;
    float max_adv_diff_unhinted_px = 0.0f;
    size_t gid_diff_hinted = 0, cluster_diff_hinted = 0, pos_diff_hinted = 0;
    float max_adv_diff_hinted_px = 0.0f;
    size_t line_count_diff_unhinted = 0, line_count_diff_hinted = 0;

    std::vector<double> t_ot, t_ft_unhint, t_ft_hint;
    t_ot.reserve(kBenchIters);
    t_ft_unhint.reserve(kBenchIters);
    t_ft_hint.reserve(kBenchIters);

    /* Warm fonts first. */
    for (size_t i = 0; i < kMainCorpus; i++) {
        LayoutOptions opt;
        opt.base_family = kCorpus[i].base_family;
        opt.lang = kCorpus[i].lang;
        opt.base_rtl = kCorpus[i].base_rtl != 0;
        opt.size_px = kCorpus[i].size_px;
        opt.max_width_px = kCorpus[i].max_width_px;
        LayoutResult lr{};
        opt.hb_mode = HbFontMode::HbOt;
        ctx.layout_paragraph(kCorpus[i].text, opt, &lr);
        opt.hb_mode = HbFontMode::HbFtUnhinted;
        ctx.layout_paragraph(kCorpus[i].text, opt, &lr);
        opt.hb_mode = HbFontMode::HbFtHinted;
        ctx.layout_paragraph(kCorpus[i].text, opt, &lr);
    }

    /* Compare outputs across all 36 paragraphs (set very wide max_width to compare shaping directly,
     * plus normal max_width to check line-wrap impact). */
    std::ofstream jf(out_dir + "/hb_funcs_comparison.json", std::ios::binary);
    jf << "{\n  \"paragraphs\": [\n";
    for (size_t i = 0; i < kMainCorpus; i++) {
        const CorpusItem &item = kCorpus[i];
        LayoutOptions opt;
        opt.base_family = item.base_family;
        opt.lang = item.lang;
        opt.base_rtl = item.base_rtl != 0;
        opt.size_px = item.size_px;
        opt.max_width_px = item.max_width_px;

        LayoutResult r_ot{}, r_fu{}, r_fh{};
        opt.hb_mode = HbFontMode::HbOt;
        ctx.layout_paragraph(item.text, opt, &r_ot);
        opt.hb_mode = HbFontMode::HbFtUnhinted;
        ctx.layout_paragraph(item.text, opt, &r_fu);
        opt.hb_mode = HbFontMode::HbFtHinted;
        ctx.layout_paragraph(item.text, opt, &r_fh);

        if (r_ot.lines.size() != r_fu.lines.size()) line_count_diff_unhinted++;
        if (r_ot.lines.size() != r_fh.lines.size()) line_count_diff_hinted++;

        /* Also compare single-line unwrapped shaping directly so line-break shifts don't hide glyph parity. */
        opt.max_width_px = 100000.0f;
        LayoutResult s_ot{}, s_fu{}, s_fh{};
        opt.hb_mode = HbFontMode::HbOt;
        ctx.layout_paragraph(item.text, opt, &s_ot);
        opt.hb_mode = HbFontMode::HbFtUnhinted;
        ctx.layout_paragraph(item.text, opt, &s_fu);
        opt.hb_mode = HbFontMode::HbFtHinted;
        ctx.layout_paragraph(item.text, opt, &s_fh);

        auto &g_ot = s_ot.lines[0].glyphs;
        auto &g_fu = s_fu.lines[0].glyphs;
        auto &g_fh = s_fh.lines[0].glyphs;
        total_glyphs += g_ot.size();

        size_t p_fu_pos = 0, p_fh_pos = 0;
        float p_fu_max = 0.0f, p_fh_max = 0.0f;
        size_t n_fu = std::min(g_ot.size(), g_fu.size());
        if (g_ot.size() != g_fu.size()) gid_diff_unhinted += std::abs(static_cast<int>(g_ot.size()) - static_cast<int>(g_fu.size()));
        for (size_t k = 0; k < n_fu; k++) {
            if (g_ot[k].glyph_id != g_fu[k].glyph_id) gid_diff_unhinted++;
            if (g_ot[k].cluster_byte != g_fu[k].cluster_byte) cluster_diff_unhinted++;
            float d = std::fabs(g_ot[k].x_advance - g_fu[k].x_advance);
            if (d > 1e-3f) {
                pos_diff_unhinted++;
                p_fu_pos++;
                p_fu_max = std::max(p_fu_max, d);
                max_adv_diff_unhinted_px = std::max(max_adv_diff_unhinted_px, d);
            }
        }

        size_t n_fh = std::min(g_ot.size(), g_fh.size());
        if (g_ot.size() != g_fh.size()) gid_diff_hinted += std::abs(static_cast<int>(g_ot.size()) - static_cast<int>(g_fh.size()));
        for (size_t k = 0; k < n_fh; k++) {
            if (g_ot[k].glyph_id != g_fh[k].glyph_id) gid_diff_hinted++;
            if (g_ot[k].cluster_byte != g_fh[k].cluster_byte) cluster_diff_hinted++;
            float d = std::fabs(g_ot[k].x_advance - g_fh[k].x_advance);
            if (d > 1e-3f) {
                pos_diff_hinted++;
                p_fh_pos++;
                p_fh_max = std::max(p_fh_max, d);
                max_adv_diff_hinted_px = std::max(max_adv_diff_hinted_px, d);
            }
        }

        jf << "    {\"id\": \"" << item.id << "\", \"glyphs\": " << g_ot.size()
           << ", \"unhinted_adv_diffs\": " << p_fu_pos
           << ", \"unhinted_max_adv_diff_px\": " << std::fixed << std::setprecision(4) << p_fu_max
           << ", \"hinted_adv_diffs\": " << p_fh_pos
           << ", \"hinted_max_adv_diff_px\": " << p_fh_max
           << ", \"width_ot\": " << s_ot.lines[0].width
           << ", \"width_ft_unhinted\": " << s_fu.lines[0].width
           << ", \"width_ft_hinted\": " << s_fh.lines[0].width
           << "}" << (i + 1 < kMainCorpus ? "," : "") << "\n";
    }

    /* Benchmark pure shaping time across 36 paragraphs x 200 iterations. */
    auto bench_mode = [&](HbFontMode mode, std::vector<double> *out_times) {
        for (int it = 0; it < kBenchIters; it++) {
            double shape_sum = 0.0;
            for (size_t i = 0; i < kMainCorpus; i++) {
                LayoutOptions opt;
                opt.base_family = kCorpus[i].base_family;
                opt.lang = kCorpus[i].lang;
                opt.base_rtl = kCorpus[i].base_rtl != 0;
                opt.size_px = kCorpus[i].size_px;
                opt.max_width_px = kCorpus[i].max_width_px;
                opt.hb_mode = mode;
                LayoutResult lr{};
                ctx.layout_paragraph(kCorpus[i].text, opt, &lr);
                shape_sum += lr.timings.shaping_us;
            }
            out_times->push_back(shape_sum);
        }
    };
    bench_mode(HbFontMode::HbOt, &t_ot);
    bench_mode(HbFontMode::HbFtUnhinted, &t_ft_unhint);
    bench_mode(HbFontMode::HbFtHinted, &t_ft_hint);

    double med_ot = percentile(t_ot, 50.0);
    double med_fu = percentile(t_ft_unhint, 50.0);
    double med_fh = percentile(t_ft_hint, 50.0);

    jf << "  ],\n  \"summary\": {\n"
       << "    \"total_glyphs\": " << total_glyphs << ",\n"
       << "    \"hb_ft_unhinted_gid_diffs\": " << gid_diff_unhinted << ",\n"
       << "    \"hb_ft_unhinted_cluster_diffs\": " << cluster_diff_unhinted << ",\n"
       << "    \"hb_ft_unhinted_adv_diffs\": " << pos_diff_unhinted << ",\n"
       << "    \"hb_ft_unhinted_max_adv_diff_px\": " << max_adv_diff_unhinted_px << ",\n"
       << "    \"hb_ft_unhinted_line_count_diffs\": " << line_count_diff_unhinted << ",\n"
       << "    \"hb_ft_hinted_gid_diffs\": " << gid_diff_hinted << ",\n"
       << "    \"hb_ft_hinted_cluster_diffs\": " << cluster_diff_hinted << ",\n"
       << "    \"hb_ft_hinted_adv_diffs\": " << pos_diff_hinted << ",\n"
       << "    \"hb_ft_hinted_max_adv_diff_px\": " << max_adv_diff_hinted_px << ",\n"
       << "    \"hb_ft_hinted_line_count_diffs\": " << line_count_diff_hinted << ",\n"
       << "    \"bench_iters\": " << kBenchIters << ",\n"
       << "    \"shaping_36para_hb_ot_med_us\": " << std::fixed << std::setprecision(2) << med_ot << ",\n"
       << "    \"shaping_36para_hb_ft_unhinted_med_us\": " << med_fu << ",\n"
       << "    \"shaping_36para_hb_ft_hinted_med_us\": " << med_fh << "\n"
       << "  }\n}\n";
    jf.close();

    std::printf("hb-funcs: glyphs=%zu | unhinted gid_diff=%zu adv_diff=%zu (max=%.4fpx) | hinted gid_diff=%zu adv_diff=%zu (max=%.4fpx) | time(36p): ot=%.1fus ft_unhint=%.1fus ft_hint=%.1fus\n",
                total_glyphs, gid_diff_unhinted, pos_diff_unhinted, max_adv_diff_unhinted_px,
                gid_diff_hinted, pos_diff_hinted, max_adv_diff_hinted_px,
                med_ot, med_fu, med_fh);
    return 0;
}

/* ============================================================================
 * Mode 4: Multi-threaded concurrent layout stress test (Question 6)
 * ============================================================================ */
int run_thread_test(const std::string &out_dir, int num_threads, int rounds_per_thread)
{
    fs::create_directories(out_dir);
    DWriteContext dw;
    if (!dw.init()) return 1;
    SharedFontStore store;

    /* Step 1: Produce single-threaded golden reference for every corpus item. */
    ThreadTextContext ref_ctx(&dw, &store);
    if (!ref_ctx.init()) return 1;

    std::vector<LayoutResult> golden(kCorpusCount);
    for (size_t i = 0; i < kCorpusCount; i++) {
        LayoutOptions opt;
        opt.base_family = kCorpus[i].base_family;
        opt.lang = kCorpus[i].lang;
        opt.base_rtl = kCorpus[i].base_rtl != 0;
        opt.size_px = kCorpus[i].size_px;
        opt.max_width_px = kCorpus[i].max_width_px;
        opt.hb_mode = HbFontMode::HbOt;
        if (!ref_ctx.layout_paragraph(kCorpus[i].text, opt, &golden[i])) {
            std::fprintf(stderr, "thread: golden failed on %zu\n", i);
            return 1;
        }
    }

    /* Step 2: Spawn worker threads sharing DWriteContext + SharedFontStore (immutable hb_font_t),
     * each with its own ThreadTextContext (per-thread FT_Library, FT_Face, hb_buffer_t, atlas). */
    std::atomic<uint64_t> total_layouts{0};
    std::atomic<uint64_t> total_mismatches{0};
    std::atomic<uint64_t> total_glyphs_checked{0};

    const double t0 = poc_now_us();
    std::vector<std::thread> workers;
    workers.reserve(static_cast<size_t>(num_threads));

    for (int tid = 0; tid < num_threads; tid++) {
        workers.emplace_back([&, tid]() {
            ThreadTextContext tctx(&dw, &store);
            if (!tctx.init()) {
                total_mismatches.fetch_add(1);
                return;
            }
            RgbaImage img;
            for (int r = 0; r < rounds_per_thread; r++) {
                for (size_t k = 0; k < kCorpusCount; k++) {
                    size_t idx = (k + static_cast<size_t>(tid * 7 + r * 3)) % kCorpusCount;
                    LayoutOptions opt;
                    opt.base_family = kCorpus[idx].base_family;
                    opt.lang = kCorpus[idx].lang;
                    opt.base_rtl = kCorpus[idx].base_rtl != 0;
                    opt.size_px = kCorpus[idx].size_px;
                    opt.max_width_px = kCorpus[idx].max_width_px;
                    opt.hb_mode = HbFontMode::HbOt;

                    LayoutResult lr{};
                    tctx.layout_paragraph(kCorpus[idx].text, opt, &lr);
                    if (r < 3) {
                        /* Also exercise per-thread FreeType rasterization concurrently. */
                        tctx.rasterize_layout(lr, opt, 4, &img, &lr);
                    }

                    const LayoutResult &ref = golden[idx];
                    bool ok = (lr.lines.size() == ref.lines.size());
                    uint64_t gcount = 0;
                    if (ok) {
                        for (size_t li = 0; li < ref.lines.size() && ok; li++) {
                            const auto &a = lr.lines[li].glyphs;
                            const auto &b = ref.lines[li].glyphs;
                            if (a.size() != b.size()) {
                                ok = false;
                                break;
                            }
                            for (size_t gi = 0; gi < a.size(); gi++) {
                                gcount++;
                                if (a[gi].font_id != b[gi].font_id ||
                                    a[gi].glyph_id != b[gi].glyph_id ||
                                    a[gi].cluster_byte != b[gi].cluster_byte ||
                                    std::fabs(a[gi].x - b[gi].x) > 1e-3f ||
                                    std::fabs(a[gi].y - b[gi].y) > 1e-3f ||
                                    std::fabs(a[gi].x_advance - b[gi].x_advance) > 1e-3f) {
                                    ok = false;
                                    break;
                                }
                            }
                        }
                    }
                    total_layouts.fetch_add(1, std::memory_order_relaxed);
                    total_glyphs_checked.fetch_add(gcount, std::memory_order_relaxed);
                    if (!ok) {
                        total_mismatches.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            }
        });
    }

    for (auto &th : workers) th.join();
    const double elapsed_ms = (poc_now_us() - t0) / 1000.0;

    std::ofstream jf(out_dir + "/thread_test.json", std::ios::binary);
    jf << "{\n"
       << "  \"threads\": " << num_threads << ",\n"
       << "  \"rounds_per_thread\": " << rounds_per_thread << ",\n"
       << "  \"total_layouts\": " << total_layouts.load() << ",\n"
       << "  \"total_glyphs_checked\": " << total_glyphs_checked.load() << ",\n"
       << "  \"mismatches\": " << total_mismatches.load() << ",\n"
       << "  \"elapsed_ms\": " << std::fixed << std::setprecision(2) << elapsed_ms << ",\n"
       << "  \"layouts_per_sec\": " << (elapsed_ms > 0.0 ? (static_cast<double>(total_layouts.load()) * 1000.0 / elapsed_ms) : 0.0) << "\n"
       << "}\n";
    jf.close();

    std::printf("thread: %d threads x %d rounds = %llu layouts (%llu glyphs checked), mismatches=%llu, elapsed=%.1f ms\n",
                num_threads, rounds_per_thread,
                static_cast<unsigned long long>(total_layouts.load()),
                static_cast<unsigned long long>(total_glyphs_checked.load()),
                static_cast<unsigned long long>(total_mismatches.load()),
                elapsed_ms);
    return total_mismatches.load() == 0 ? 0 : 1;
}

/* ============================================================================
 * Mode 5: Cluster level & ligature caret mapping experiments (Question 7)
 * ============================================================================ */
int run_clusters(const std::string &out_dir)
{
    fs::create_directories(out_dir);
    DWriteContext dw;
    if (!dw.init()) return 1;
    SharedFontStore store;
    ThreadTextContext ctx(&dw, &store);
    if (!ctx.init()) return 1;

    struct ClusterSample {
        const char *name;
        const char *family;
        const char *lang;
        hb_direction_t dir;
        hb_script_t script;
        const char *utf8;
    };

    const ClusterSample samples[] = {
        {"latin_nfd_combining", "Segoe UI", "en-US", HB_DIRECTION_LTR, HB_SCRIPT_LATIN, "e\xCC\x81x"},
        {"latin_ligature_office", "Calibri", "en-US", HB_DIRECTION_LTR, HB_SCRIPT_LATIN, "office"},
        {"latin_ligature_segoe", "Segoe UI", "en-US", HB_DIRECTION_LTR, HB_SCRIPT_LATIN, "office"},
        {"arabic_lam_alef_tashkeel", "Segoe UI", "ar-SA", HB_DIRECTION_RTL, HB_SCRIPT_ARABIC, "\xD9\x84\xD9\x8E\xD8\xA7"},
        {"devanagari_ki_reordered", "Nirmala UI", "hi-IN", HB_DIRECTION_LTR, HB_SCRIPT_DEVANAGARI, "\xE0\xA4\x95\xE0\xA4\xBF"},
        {"devanagari_ksha_conjunct", "Nirmala UI", "hi-IN", HB_DIRECTION_LTR, HB_SCRIPT_DEVANAGARI, "\xE0\xA4\x95\xE0\xA5\x8D\xE0\xA4\xB7"},
        {"emoji_zwj_family", "Segoe UI Emoji", "en-US", HB_DIRECTION_LTR, HB_SCRIPT_COMMON,
         "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7\xE2\x80\x8D\xF0\x9F\x91\xA6"}
    };

    const hb_buffer_cluster_level_t levels[3] = {
        HB_BUFFER_CLUSTER_LEVEL_MONOTONE_GRAPHEMES,
        HB_BUFFER_CLUSTER_LEVEL_MONOTONE_CHARACTERS,
        HB_BUFFER_CLUSTER_LEVEL_CHARACTERS
    };
    const char *level_names[3] = {"MONOTONE_GRAPHEMES(0)", "MONOTONE_CHARACTERS(1)", "CHARACTERS(2)"};

    std::ofstream jf(out_dir + "/cluster_mapping.json", std::ios::binary);
    jf << "{\n  \"cluster_levels\": [\n";

    hb_buffer_t *buf = hb_buffer_create();
    for (size_t si = 0; si < sizeof(samples) / sizeof(samples[0]); si++) {
        const auto &s = samples[si];
        FallbackMapResult fb = dw.resolve_family(s.family);
        uint32_t fid = fb.found ? store.load_font(fb.font_path_utf8, fb.face_index, fb.family_name_utf8) : 0;
        hb_font_t *font = store.get_immutable_hb_ot_font(fid, 20.0f);

        size_t slen = std::strlen(s.utf8);
        std::vector<char> gbrks(slen, GRAPHEMEBREAK_NOBREAK);
        set_graphemebreaks_utf8(reinterpret_cast<const utf8_t *>(s.utf8), slen, s.lang, gbrks.data());
        std::vector<size_t> gbounds = {0};
        for (size_t b = 0; b < slen; b++) {
            if (gbrks[b] == GRAPHEMEBREAK_BREAK) gbounds.push_back(b + 1);
        }

        jf << "    {\n"
           << "      \"name\": \"" << s.name << "\",\n"
           << "      \"family\": \"" << s.family << "\",\n"
           << "      \"utf8_bytes\": " << slen << ",\n"
           << "      \"grapheme_boundaries\": [";
        for (size_t bi = 0; bi < gbounds.size(); bi++) {
            jf << gbounds[bi] << (bi + 1 < gbounds.size() ? ", " : "");
        }
        jf << "],\n      \"levels\": {\n";

        for (int li = 0; li < 3; li++) {
            hb_buffer_reset(buf);
            hb_buffer_set_cluster_level(buf, levels[li]);
            hb_buffer_add_utf8(buf, s.utf8, static_cast<int>(slen), 0, static_cast<int>(slen));
            hb_buffer_set_direction(buf, s.dir);
            hb_buffer_set_script(buf, s.script);
            hb_buffer_set_language(buf, hb_language_from_string(s.lang, -1));
            hb_shape(font, buf, nullptr, 0);

            unsigned int cnt = 0;
            const hb_glyph_info_t *infos = hb_buffer_get_glyph_infos(buf, &cnt);
            const hb_glyph_position_t *pos = hb_buffer_get_glyph_positions(buf, &cnt);

            jf << "        \"" << level_names[li] << "\": [";
            for (unsigned int gi = 0; gi < cnt; gi++) {
                jf << "{\"gid\": " << infos[gi].codepoint
                   << ", \"cluster\": " << infos[gi].cluster
                   << ", \"adv_px\": " << std::fixed << std::setprecision(2)
                   << (static_cast<float>(pos[gi].x_advance) / 64.0f) << "}";
                if (gi + 1 < cnt) jf << ", ";
            }
            jf << "]" << (li < 2 ? "," : "") << "\n";
        }
        jf << "      }\n    }" << (si + 1 < sizeof(samples) / sizeof(samples[0]) ? "," : "") << "\n";
    }

    /* Probe OpenType GDEF LigCaretList coverage on common Windows system fonts. */
    const char *lig_fonts[] = {
        "Segoe UI", "Calibri", "Cambria", "Consolas", "Arial",
        "Times New Roman", "Georgia", "Tahoma", "Nirmala UI", "Microsoft YaHei"
    };
    const char *lig_words[] = {"fi", "fl", "ffi", "ffl", "\xD9\x84\xD8\xA7"}; /* fi, fl, ffi, ffl, Arabic Lam-Alef */

    jf << "  ],\n  \"gdef_ligature_carets\": [\n";
    for (size_t fi = 0; fi < sizeof(lig_fonts) / sizeof(lig_fonts[0]); fi++) {
        FallbackMapResult fb = dw.resolve_family(lig_fonts[fi]);
        uint32_t fid = fb.found ? store.load_font(fb.font_path_utf8, fb.face_index, fb.family_name_utf8) : 0;
        hb_font_t *font = store.get_immutable_hb_ot_font(fid, 20.0f);

        jf << "    {\"family\": \"" << lig_fonts[fi] << "\", \"ligatures\": [";
        bool first_lig = true;
        for (size_t wi = 0; wi < sizeof(lig_words) / sizeof(lig_words[0]); wi++) {
            if (!font) continue;
            hb_buffer_reset(buf);
            hb_buffer_add_utf8(buf, lig_words[wi], -1, 0, -1);
            hb_buffer_set_direction(buf, wi == 4 ? HB_DIRECTION_RTL : HB_DIRECTION_LTR);
            hb_buffer_set_script(buf, wi == 4 ? HB_SCRIPT_ARABIC : HB_SCRIPT_LATIN);
            hb_shape(font, buf, nullptr, 0);

            unsigned int cnt = 0;
            const hb_glyph_info_t *infos = hb_buffer_get_glyph_infos(buf, &cnt);
            const hb_glyph_position_t *pos = hb_buffer_get_glyph_positions(buf, &cnt);
            if (cnt == 1) { /* Actually formed a single ligature glyph! */
                unsigned int caret_cnt = 8;
                hb_position_t carets[8]{};
                hb_ot_layout_get_ligature_carets(font, wi == 4 ? HB_DIRECTION_RTL : HB_DIRECTION_LTR,
                                                 infos[0].codepoint, 0, &caret_cnt, carets);
                if (!first_lig) jf << ", ";
                first_lig = false;
                jf << "{\"word\": \"" << (wi == 4 ? "lam-alef" : lig_words[wi])
                   << "\", \"gid\": " << infos[0].codepoint
                   << ", \"adv_px\": " << std::fixed << std::setprecision(2) << (static_cast<float>(pos[0].x_advance) / 64.0f)
                   << ", \"gdef_caret_count\": " << caret_cnt
                   << ", \"carets_px\": [";
                for (unsigned int ci = 0; ci < caret_cnt; ci++) {
                    jf << (static_cast<float>(carets[ci]) / 64.0f) << (ci + 1 < caret_cnt ? ", " : "");
                }
                jf << "]}";
            }
        }
        jf << "]}" << (fi + 1 < sizeof(lig_fonts) / sizeof(lig_fonts[0]) ? "," : "") << "\n";
    }
    jf << "  ]\n}\n";
    jf.close();
    hb_buffer_destroy(buf);

    std::printf("clusters: wrote cluster_mapping.json to %s\n", out_dir.c_str());
    return 0;
}

} /* namespace */

int main(int argc, char **argv)
{
    std::string mode = "render";
    std::string out_dir = "out/neon/poc-t1";
    int threads = 8;
    int rounds = 250;

    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a.rfind("--mode=", 0) == 0) mode = a.substr(7);
        else if (a.rfind("--out=", 0) == 0) out_dir = a.substr(6);
        else if (a.rfind("--threads=", 0) == 0) threads = std::max(1, std::atoi(a.substr(10).c_str()));
        else if (a.rfind("--rounds=", 0) == 0) rounds = std::max(1, std::atoi(a.substr(9).c_str()));
    }

    if (mode == "render") return run_render(out_dir);
    if (mode == "perf") return run_perf(out_dir);
    if (mode == "hb-funcs") return run_hb_funcs(out_dir);
    if (mode == "thread") return run_thread_test(out_dir, threads, rounds);
    if (mode == "clusters") return run_clusters(out_dir);

    std::fprintf(stderr, "Unknown mode: %s (expected render|perf|hb-funcs|thread|clusters)\n", mode.c_str());
    return 2;
}
