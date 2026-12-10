#pragma once

#include "viewer_imu.hpp"
#include "viewer_scene.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace pollux {

enum class PipelineMode {
    Hybrid_116_Plus_Detail,
    FastFill_116_Only,
    Full_466_Native
};

inline const char* pipeline_mode_label(PipelineMode m) {
    switch (m) {
        case PipelineMode::Hybrid_116_Plus_Detail: return "混合 116+细节";
        case PipelineMode::FastFill_116_Only: return "仅 116 填充";
        case PipelineMode::Full_466_Native: return "原生 466";
    }
    return "混合";
}

enum class DebugOverlay {
    None,
    WireframeBounds,
    DetailPassMask,
    OverdrawHeatmap,
    UvChecker
};

inline const char* debug_overlay_label(DebugOverlay o) {
    switch (o) {
        case DebugOverlay::None: return "无";
        case DebugOverlay::WireframeBounds: return "线框";
        case DebugOverlay::DetailPassMask: return "细节像素";
        case DebugOverlay::OverdrawHeatmap: return "Overdraw";
        case DebugOverlay::UvChecker: return "UV棋盘";
    }
    return "无";
}

struct RenderStats {
    int phase1_pixels = 0;
    int phase2_detail_pixels = 0;
    float detail_screen_pct = 0.0f;
    float avg_overdraw = 0.0f;
    int max_overdraw = 0;
    int total_primitives = 0;
    int culled_primitives = 0;
    float render_ms = 0.0f;
    bool used_view_table = false;
    int active_view_cell = -1;
    int runtime_dot_tests = 0;
    bool used_precomputed_order = false;
};

class ViewerRenderer {
public:
    static constexpr int kFastSize = ViewerScene::kFastSize; // 116
    static constexpr int kFullSize = ViewerScene::kFullSize; // 466

    ViewerRenderer();

    void render(ViewerScene& scene,
                const ViewerImu& imu,
                double elapsed_ms,
                PipelineMode mode,
                DebugOverlay overlay,
                bool use_fixed_point,
                int selected_idx,
                bool use_view_table = true);

    const uint16_t* rgb565_116() const { return fb116_.data(); }
    const uint16_t* rgb565_466() const { return fb466_.data(); }
    const uint32_t* argb8888_data() const { return preview32_.data(); }
    const RenderStats& stats() const { return stats_; }

    int hit_test(const ViewerScene& scene, float px466, float py466) const;

    struct Span {
        int x0 = 0;
        int x1 = -1;
    };

    struct TargetBuf {
        int size = 0;
        uint16_t* color = nullptr;
        uint8_t* overdraw = nullptr;
        uint8_t* detail_mask = nullptr;
        const Span* circle_spans = nullptr;
        int* pixel_counter = nullptr;
        bool mark_detail = false;
    };

private:

    struct ProjVert {
        float sx = 0.0f, sy = 0.0f;
        int32_t sx_q16 = 0, sy_q16 = 0;
        float u = 0.0f, v = 0.0f;
        int32_t u_q16 = 0, v_q16 = 0;
    };

    struct DrawItem {
        int prim_index = 0;
        float depth = 0.0f;
        float light_shade = 1.0f;
        bool culled = false;
        int active_bit = -1;
        int second_bit = -1;
        std::vector<ProjVert> poly_verts;
        std::vector<ProjVert> postproc_verts;
        float anchor_sx = 0.0f;
        float anchor_sy = 0.0f;
        float volume_step_sx = 0.0f;
        float volume_step_sy = 0.0f;
        float ellipse_rx_x = 0.0f, ellipse_rx_y = 0.0f;
        float ellipse_ry_x = 0.0f, ellipse_ry_y = 0.0f;
        std::array<std::array<float, 2>, 2> volume_pair_origins{};
    };

    void init_circle_lut();
    void clear_target(TargetBuf& dst, uint16_t bg565);
    void upscale_116_to_466(uint16_t bg565);

    void prepare_draw_items(ViewerScene& scene,
                            const ViewerImu& imu,
                            const OrthoBasis& basis,
                            double elapsed_ms,
                            bool use_fixed_point,
                            float buf_scale,
                            float buf_center,
                            const ViewTableCell* active_cell,
                            bool count_stats,
                            std::vector<DrawItem>& out_items);

    int lookup_view_cell(const ViewTable& vt, double pitch, double yaw);

    void rasterize_convex_poly(TargetBuf& dst,
                               const ViewerPrimitive& prim,
                               const DrawItem& item,
                               const ViewerScene& scene,
                               const OrthoBasis& basis,
                               bool use_fixed_point,
                               bool force_uv_checker);

    void draw_poly_border(TargetBuf& dst, const DrawItem& item, uint16_t col565);

    void draw_bitmask(TargetBuf& dst,
                      const ViewerPrimitive& prim,
                      const DrawItem& item,
                      float scale_factor,
                      bool contour_only);

    void draw_volume_pair(TargetBuf& dst,
                          const ViewerPrimitive& prim,
                          const DrawItem& item,
                          const ViewerImu& imu,
                          const OrthoBasis& basis,
                          float scale_factor);

    void draw_postproc_layer(TargetBuf& dst,
                             const ViewerPrimitive& prim,
                             const DrawItem& item,
                             const ViewerScene& scene,
                             const OrthoBasis& basis,
                             float scale_factor);

    void draw_ellipse(TargetBuf& dst,
                      const ViewerPrimitive& prim,
                      const DrawItem& item,
                      float scale_factor,
                      bool border_only);

    void build_preview(const ViewerScene& scene,
                       const std::vector<DrawItem>& items_466,
                       DebugOverlay overlay,
                       int selected_idx);

    void draw_preview_line(int x0, int y0, int x1, int y1, uint32_t argb);
    void draw_preview_rect(int x0, int y0, int x1, int y1, uint32_t argb);

    std::array<Span, kFullSize> circle_spans_{};
    std::vector<uint8_t> circle_edge_alpha_;
    std::vector<uint16_t> fb116_;
    std::vector<uint8_t> overdraw116_;
    std::vector<uint16_t> fb466_;
    std::vector<uint8_t> overdraw466_;
    std::vector<uint8_t> detail_mask466_;
    std::vector<uint32_t> preview32_;
    Texture565 debug_checker_;
    RenderStats stats_{};
    int last_cell_p_ = -1;
    int last_cell_y_ = -1;
};

} // namespace pollux
