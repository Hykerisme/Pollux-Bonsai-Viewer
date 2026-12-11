#pragma once

#include "expr_eval.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace pollux {

struct Rgba8 {
    uint8_t r = 255;
    uint8_t g = 255;
    uint8_t b = 255;
    uint8_t a = 255;
};

inline uint16_t pack_rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return static_cast<uint16_t>(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

inline void unpack_rgb565(uint16_t c, uint8_t& r, uint8_t& g, uint8_t& b) {
    r = static_cast<uint8_t>(((c >> 11) & 0x1F) * 255 / 31);
    g = static_cast<uint8_t>(((c >> 5) & 0x3F) * 255 / 63);
    b = static_cast<uint8_t>((c & 0x1F) * 255 / 31);
}

struct Texture565 {
    std::string id;
    int w = 0;
    int h = 0;
    bool grayscale = false;
    std::vector<uint16_t> pixels;
    std::vector<uint8_t> gray_pixels;
    std::string source_info;

    uint8_t sample_gray(float u, float v) const {
        if (w <= 0 || h <= 0 || gray_pixels.empty()) return 255;
        float fu = u - std::floor(u), fv = v - std::floor(v);
        int x = std::min(w - 1, std::max(0, static_cast<int>(fu * w)));
        int y = std::min(h - 1, std::max(0, static_cast<int>(fv * h)));
        return gray_pixels[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)];
    }

    uint16_t sample_nearest(float u, float v) const {
        if (w <= 0 || h <= 0 || pixels.empty()) return 0xFFFF;
        // Wrap UVs into [0, 1)
        float fu = u - std::floor(u);
        float fv = v - std::floor(v);
        int tx = static_cast<int>(fu * static_cast<float>(w));
        int ty = static_cast<int>(fv * static_cast<float>(h));
        if (tx < 0) tx = 0;
        if (tx >= w) tx = w - 1;
        if (ty < 0) ty = 0;
        if (ty >= h) ty = h - 1;
        return pixels[static_cast<size_t>(ty) * static_cast<size_t>(w) + static_cast<size_t>(tx)];
    }

    uint16_t sample_q16(int32_t u_q16, int32_t v_q16) const {
        if (w <= 0 || h <= 0 || pixels.empty()) return 0xFFFF;
        uint32_t fu = static_cast<uint32_t>(u_q16) & 0xFFFFu;
        uint32_t fv = static_cast<uint32_t>(v_q16) & 0xFFFFu;
        int tx = static_cast<int>((fu * static_cast<uint32_t>(w)) >> 16);
        int ty = static_cast<int>((fv * static_cast<uint32_t>(h)) >> 16);
        if (tx >= w) tx = w - 1;
        if (ty >= h) ty = h - 1;
        return pixels[static_cast<size_t>(ty) * static_cast<size_t>(w) + static_cast<size_t>(tx)];
    }
};

enum class PrimitiveType {
    ConvexPoly,
    Bitmask1Bit,
    Ellipse,
    VolumePair,
    PostProcLayer
};

inline const char* primitive_type_tag(PrimitiveType t) {
    switch (t) {
        case PrimitiveType::ConvexPoly: return "POLY";
        case PrimitiveType::Bitmask1Bit: return "1BIT";
        case PrimitiveType::Ellipse: return "ELLIP";
        case PrimitiveType::VolumePair: return "VOL2";
        case PrimitiveType::PostProcLayer: return "POST";
    }
    return "PRIM";
}

enum class BitmaskMode {
    Anim,
    MultiView,
    Volume
};

enum class PostProcBlend {
    Screen,
    Alpha,
    Add,
    Multiply
};

inline const char* bitmask_mode_label(BitmaskMode m) {
    switch (m) {
        case BitmaskMode::Anim: return "Anim";
        case BitmaskMode::MultiView: return "MultiView";
        case BitmaskMode::Volume: return "Volume";
    }
    return "Anim";
}

struct AnimScalar {
    float base = 0.0f;
    std::string expr;
    CompiledExpr compiled;
    bool has_error = false;
    std::string error_msg;
    float value = 0.0f;

    void set(float v, const std::string& e = "") {
        base = v;
        expr = e;
        recompile();
        value = v;
    }

    void recompile() {
        std::string err;
        has_error = !compiled.compile(expr, err);
        error_msg = err;
    }

    float eval(ExprVars& vars) {
        if (compiled.empty() || has_error) {
            value = base;
            return value;
        }
        vars["base"] = static_cast<double>(base);
        value = static_cast<float>(compiled.eval(vars, static_cast<double>(base)));
        return value;
    }
};

struct PolyVertex {
    AnimScalar x;
    AnimScalar y;
    AnimScalar z;
    float u = 0.0f;
    float v = 0.0f;

    void recompile() {
        x.recompile();
        y.recompile();
        z.recompile();
    }

    void eval(ExprVars& vars) {
        x.eval(vars);
        y.eval(vars);
        z.eval(vars);
    }
};

struct ViewerPrimitive {
    int id = 0;
    std::string name;
    PrimitiveType type = PrimitiveType::ConvexPoly;
    bool visible = true;
    bool detail_pass = false;
    float z_bias = 0.0f;

    // --- ConvexPoly fields ---
    std::vector<PolyVertex> vertices;
    bool has_normal = false;
    float nx = 0.0f, ny = 0.0f, nz = 1.0f;
    bool backface_cull = true;
    bool pixel_cull = true;
    int render_order = -1;
    float parallax_strength = 0.0f;
    std::string alpha_texture_id;
    int alpha_texture_index = -1;
    std::string height_texture_id;
    int height_texture_index = -1;
    float parallax_max_offset = 0.04f;
    bool use_lighting = true;

    Rgba8 color{200, 200, 200, 255};
    std::string texture_id;
    int texture_index = -1;
    float uv_scale_u = 1.0f;
    float uv_scale_v = 1.0f;
    float uv_offset_u = 0.0f;
    float uv_offset_v = 0.0f;
    float uv_rot_deg = 0.0f;

    bool draw_border = false;
    Rgba8 border_color{20, 26, 36, 255};

    // --- Bitmask1Bit & Ellipse shared anchor ---
    AnimScalar pos_x;
    AnimScalar pos_y;
    AnimScalar pos_z;

    // --- Bitmask1Bit fields (1 byte = 8 frames / views / slices) ---
    int mask_w = 0;
    int mask_h = 0;
    std::vector<uint8_t> bitplanes;
    BitmaskMode bitmask_mode = BitmaskMode::Anim;
    float mask_scale = 1.0f;
    float anim_fps = 8.0f;
    std::string view_axis = "angle_z";
    float angle_min = 0.0f;
    float angle_max = 90.0f;
    bool dither_interp = false;
    float slice_step_x = 0.0f;
    float slice_step_y = 0.0f;
    float slice_step_z = 3.0f;
    bool has_slice_colors = false;
    std::array<Rgba8, 8> slice_colors{};
    std::string generator_name;

    // --- Ellipse fields ---
    float rx = 20.0f;
    float ry = 20.0f;
    bool has_ellipse_axes = false;
    std::array<std::array<float, 3>, 3> ellipse_axes{};

    int volume_pair_w = 0;
    int volume_pair_h = 0;
    float volume_pair_scale = 1.0f;
    std::array<std::vector<uint8_t>, 2> volume_pair_bits;
    std::array<Rgba8, 2> volume_pair_colors{};
    std::array<std::array<float, 3>, 2> volume_pair_origins{};
    std::array<std::array<float, 3>, 2> volume_pair_normals{};
    std::array<std::array<float, 3>, 2> volume_pair_u{};
    std::array<std::array<float, 3>, 2> volume_pair_v{};
    std::array<float, 2> volume_pair_steps{};
    float volume_blend_pitch_min = 10.0f;
    float volume_blend_pitch_max = 60.0f;
    float volume_deform_strength = 1.0f;
    int postproc_layers = 1;
    float postproc_spacing = 0.0f;
    float postproc_deform_strength = 1.0f;
    PostProcBlend postproc_blend = PostProcBlend::Screen;

    // --- Runtime read-only telemetry (updated per frame by renderer) ---
    bool runtime_culled = false;
    bool runtime_table_culled = false;
    bool runtime_dot_tested = false;
    float runtime_depth = 0.0f;
    int runtime_active_bit = -1;
    int runtime_bbox_x0 = 0;
    int runtime_bbox_y0 = 0;
    int runtime_bbox_x1 = -1;
    int runtime_bbox_y1 = -1;

    void recompile_all() {
        pos_x.recompile();
        pos_y.recompile();
        pos_z.recompile();
        for (auto& v : vertices) {
            v.recompile();
        }
    }

    void evaluate_all(ExprVars& vars) {
        pos_x.eval(vars);
        pos_y.eval(vars);
        pos_z.eval(vars);
        for (auto& v : vertices) {
            v.eval(vars);
        }
    }
};

struct ViewTableCell {
    std::vector<int> draw; // 0-based primitive indices sorted back-to-front
    std::vector<int> test; // subset of draw indices requiring runtime backface dot test
    bool dynamic_sort = false;
};

struct ViewTable {
    bool enabled = false;
    float pitch_min = 10.0f;
    float pitch_max = 60.0f;
    int pitch_cells = 0;
    float yaw_min = -15.0f;
    float yaw_max = 105.0f;
    int yaw_cells = 0;
    std::vector<ViewTableCell> cells; // size == pitch_cells * yaw_cells

    bool valid() const {
        return enabled && pitch_cells > 0 && yaw_cells > 0 &&
               pitch_max > pitch_min && yaw_max > yaw_min &&
               cells.size() == static_cast<size_t>(pitch_cells * yaw_cells);
    }
};

struct ViewerScene {
    static constexpr int kFastSize = 116;
    static constexpr int kFullSize = 466;

    std::string title = "未命名混合盆景";
    uint8_t bg_r = 10;
    uint8_t bg_g = 15;
    uint8_t bg_b = 24;
    float world_scale = 1.0f;
    double default_pitch = 28.0;
    double default_yaw = 45.0;
    float parallax_max_offset = 0.04f;
    float postproc_alpha = 1.0f;

    std::vector<Texture565> textures;
    std::unordered_map<std::string, int> texture_map;
    std::vector<ViewerPrimitive> primitives;
    ViewTable view_table;

    void resolve_textures() {
        texture_map.clear();
        for (size_t i = 0; i < textures.size(); ++i) {
            texture_map[textures[i].id] = static_cast<int>(i);
        }
        for (auto& p : primitives) {
            if (!p.texture_id.empty()) {
                auto it = texture_map.find(p.texture_id);
                p.texture_index = (it != texture_map.end()) ? it->second : -1;
            } else {
                p.texture_index = -1;
            }
            auto ai = texture_map.find(p.alpha_texture_id);
            p.alpha_texture_index = ai == texture_map.end() ? -1 : ai->second;
            auto hi = texture_map.find(p.height_texture_id);
            p.height_texture_index = hi == texture_map.end() ? -1 : hi->second;
        }
    }

    void evaluate_all(ExprVars& vars) {
        for (auto& p : primitives) {
            p.evaluate_all(vars);
        }
    }
};

} // namespace pollux
