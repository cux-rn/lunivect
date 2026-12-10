#include "lunivect/audio.h"
#include "lunivect/render2d.h"
#include "lunivect/ui.h"

typedef struct SpectrumView {
    const float *bins;
    uint32_t bin_count;
} SpectrumView;

static void draw_spectrum_bars(LnvUi *ui, LnvNode node, LnvCanvas *canvas, LnvRect bounds, void *user)
{
    const SpectrumView *sv = (const SpectrumView *)user;
    LnvPaint bar_paint = lnv_paint_solid(lnv_color8(56u, 189u, 248u, 255u));
    uint32_t i, n;
    LNV_UNUSED(ui);
    LNV_UNUSED(node);
    if (!sv || !sv->bins || sv->bin_count == 0u) return;
    n = sv->bin_count < 32u ? sv->bin_count : 32u;
    for (i = 0u; i < n; ++i) {
        float norm = (sv->bins[i] + 96.0f) / 96.0f;
        float h, w = bounds.w / (float)n;
        if (norm < 0.05f) norm = 0.05f;
        if (norm > 1.0f) norm = 1.0f;
        h = norm * bounds.h;
        lnv_canvas_fill_rect(canvas, lnv_rect(bounds.x + (float)i * w, bounds.y + bounds.h - h, w - 2.0f, h), &bar_paint);
    }
}

LnvResult setup_spectrum_canvas(LnvUi *ui, LnvNode canvas_node, LnvAudioOutput *out, SpectrumView *view, LnvAudioTap *out_tap)
{
    LnvAudioTapDesc td = lnv_audio_tap_desc_default();
    LnvResult r;
    td.bus = lnv_audio_output_master_bus(out);
    td.fft_size = 2048u;
    r = lnv_audio_tap_create(out, &td, out_tap);
    if (r != LNV_OK) return r;
    return lnv_ui_canvas_set_draw(ui, canvas_node, draw_spectrum_bars, view);
}
