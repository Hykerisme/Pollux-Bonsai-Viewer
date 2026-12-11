#include "viewer_renderer.hpp"
#include "viewer_io.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace pollux {

namespace {

constexpr float kPiF = 3.14159265358979323846f;
constexpr float kDeg2RadF = kPiF / 180.0f;
constexpr int32_t kQ16One = 1 << 16;

inline float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

inline uint16_t shade_rgb565(uint16_t c, float shade) {
    uint8_t r, g, b;
    unpack_rgb565(c, r, g, b);
    int ir = std::clamp(static_cast<int>(std::lround(static_cast<float>(r) * shade)), 0, 255);
    int ig = std::clamp(static_cast<int>(std::lround(static_cast<float>(g) * shade)), 0, 255);
    int ib = std::clamp(static_cast<int>(std::lround(static_cast<float>(b) * shade)), 0, 255);
    return pack_rgb565(static_cast<uint8_t>(ir), static_cast<uint8_t>(ig), static_cast<uint8_t>(ib));
}

inline uint16_t modulate_rgb565(uint16_t texel, Rgba8 tint, float shade) {
    uint8_t tr, tg, tb;
    unpack_rgb565(texel, tr, tg, tb);
    float s = shade / 255.0f;
    int r = std::clamp(static_cast<int>(std::lround(static_cast<float>(tr) * static_cast<float>(tint.r) * s)), 0, 255);
    int g = std::clamp(static_cast<int>(std::lround(static_cast<float>(tg) * static_cast<float>(tint.g) * s)), 0, 255);
    int b = std::clamp(static_cast<int>(std::lround(static_cast<float>(tb) * static_cast<float>(tint.b) * s)), 0, 255);
    return pack_rgb565(static_cast<uint8_t>(r), static_cast<uint8_t>(g), static_cast<uint8_t>(b));
}

inline uint16_t blend_rgb565_alpha(uint16_t dst, uint16_t src, uint8_t alpha) {
    if (alpha == 255) return src;
    if (alpha == 0) return dst;
    uint8_t sr, sg, sb, dr, dg, db;
    unpack_rgb565(src, sr, sg, sb);
    unpack_rgb565(dst, dr, dg, db);
    uint32_t a = alpha;
    uint32_t inv = 255u - a;
    uint8_t nr = static_cast<uint8_t>((sr * a + dr * inv) / 255u);
    uint8_t ng = static_cast<uint8_t>((sg * a + dg * inv) / 255u);
    uint8_t nb = static_cast<uint8_t>((sb * a + db * inv) / 255u);
    return pack_rgb565(nr, ng, nb);
}

inline int32_t float_to_q16(float v) {
    double scaled = static_cast<double>(v) * static_cast<double>(kQ16One);
    if (scaled > 2147483000.0) return 2147483000;
    if (scaled < -2147483000.0) return -2147483000;
    return static_cast<int32_t>(std::llround(scaled));
}

inline void write_target_pixel(ViewerRenderer::TargetBuf& dst, int x, int y, uint16_t col565, uint8_t alpha) {
    if (y < 0 || y >= dst.size || x < 0 || x >= dst.size || alpha == 0) return;
    if (dst.circle_spans) {
        const auto sp = dst.circle_spans[y];
        if (x < sp.x0 || x > sp.x1) return;
    }
    const size_t idx = static_cast<size_t>(y) * static_cast<size_t>(dst.size) + static_cast<size_t>(x);
    dst.color[idx] = blend_rgb565_alpha(dst.color[idx], col565, alpha);
    if (dst.overdraw && dst.overdraw[idx] < 255) {
        ++dst.overdraw[idx];
    }
    if (dst.mark_detail && dst.detail_mask) {
        dst.detail_mask[idx] = 1;
    }
    if (dst.pixel_counter) {
        ++(*dst.pixel_counter);
    }
}

void transform_uv(float u, float v, const ViewerPrimitive& prim, float& out_u, float& out_v) {
    float su = u * prim.uv_scale_u;
    float sv = v * prim.uv_scale_v;
    if (std::fabs(prim.uv_rot_deg) > 1e-4f) {
        float rad = prim.uv_rot_deg * kDeg2RadF;
        float ca = std::cos(rad), sa = std::sin(rad);
        float cu = su - 0.5f, cv = sv - 0.5f;
        su = cu * ca - cv * sa + 0.5f;
        sv = cu * sa + cv * ca + 0.5f;
    }
    out_u = su + prim.uv_offset_u;
    out_v = sv + prim.uv_offset_v;
}

} // namespace

ViewerRenderer::ViewerRenderer()
    : circle_edge_alpha_(kFullSize * kFullSize, 0),
      fb116_(kFastSize * kFastSize, 0),
      overdraw116_(kFastSize * kFastSize, 0),
      fb466_(kFullSize * kFullSize, 0),
      overdraw466_(kFullSize * kFullSize, 0),
      detail_mask466_(kFullSize * kFullSize, 0),
      preview32_(kFullSize * kFullSize, 0) {
    init_circle_lut();
    debug_checker_ = make_procedural_texture("_debug_checker", "checker", 32);
}

void ViewerRenderer::init_circle_lut() {
    const float cx = (kFullSize - 1) * 0.5f;
    const float cy = (kFullSize - 1) * 0.5f;
    const float radius = kFullSize * 0.5f - 0.5f;

    for (int y = 0; y < kFullSize; ++y) {
        int x_min = kFullSize;
        int x_max = -1;
        for (int x = 0; x < kFullSize; ++x) {
            float d = std::hypot(static_cast<float>(x) - cx, static_cast<float>(y) - cy);
            float cov = clampf(radius + 0.5f - d, 0.0f, 1.0f);
            uint8_t a = static_cast<uint8_t>(std::lround(cov * 255.0f));
            circle_edge_alpha_[static_cast<size_t>(y) * kFullSize + x] = a;
            if (a > 0) {
                if (x < x_min) x_min = x;
                if (x > x_max) x_max = x;
            }
        }
        circle_spans_[y] = {x_min, x_max};
    }
}

void ViewerRenderer::clear_target(TargetBuf& dst, uint16_t bg565) {
    const size_t total = static_cast<size_t>(dst.size) * static_cast<size_t>(dst.size);
    std::fill(dst.color, dst.color + total, bg565);
    if (dst.overdraw) std::fill(dst.overdraw, dst.overdraw + total, 0);
    if (dst.detail_mask) std::fill(dst.detail_mask, dst.detail_mask + total, 0);
}

void ViewerRenderer::upscale_116_to_466(uint16_t bg565) {
    std::fill(fb466_.begin(), fb466_.end(), bg565);
    std::fill(overdraw466_.begin(), overdraw466_.end(), 0);
    std::fill(detail_mask466_.begin(), detail_mask466_.end(), 0);

    // Nearest-neighbor 4x upscale: 116x116 -> 464x464 centered at (1, 1) on 466x466
    for (int sy = 0; sy < kFastSize; ++sy) {
        const uint16_t* src_row = fb116_.data() + static_cast<size_t>(sy) * kFastSize;
        const uint8_t* od_row = overdraw116_.data() + static_cast<size_t>(sy) * kFastSize;
        const int dy0 = 1 + sy * 4;
        for (int sx = 0; sx < kFastSize; ++sx) {
            const uint16_t c = src_row[sx];
            const uint8_t od = od_row[sx];
            const int dx0 = 1 + sx * 4;
            for (int oy = 0; oy < 4; ++oy) {
                uint16_t* dst_row = fb466_.data() + static_cast<size_t>(dy0 + oy) * kFullSize + dx0;
                uint8_t* dod_row = overdraw466_.data() + static_cast<size_t>(dy0 + oy) * kFullSize + dx0;
                dst_row[0] = c; dst_row[1] = c; dst_row[2] = c; dst_row[3] = c;
                dod_row[0] = od; dod_row[1] = od; dod_row[2] = od; dod_row[3] = od;
            }
        }
    }
}

int ViewerRenderer::lookup_view_cell(const ViewTable& vt, double pitch, double yaw) {
    if (!vt.valid()) return -1;
    if (pitch < vt.pitch_min - 2.0 || pitch > vt.pitch_max + 2.0 ||
        yaw < vt.yaw_min - 2.0 || yaw > vt.yaw_max + 2.0) {
        last_cell_p_ = -1;
        last_cell_y_ = -1;
        return -1;
    }

    const float dp = (vt.pitch_max - vt.pitch_min) / static_cast<float>(vt.pitch_cells);
    const float dy = (vt.yaw_max - vt.yaw_min) / static_cast<float>(vt.yaw_cells);
    const float hyst = 0.35f;

    int ip = std::clamp(static_cast<int>(std::floor((static_cast<float>(pitch) - vt.pitch_min) / dp)), 0, vt.pitch_cells - 1);
    int iy = std::clamp(static_cast<int>(std::floor((static_cast<float>(yaw) - vt.yaw_min) / dy)), 0, vt.yaw_cells - 1);

    if (last_cell_p_ >= 0 && last_cell_p_ < vt.pitch_cells) {
        float cp0 = vt.pitch_min + last_cell_p_ * dp;
        float cp1 = cp0 + dp;
        if (pitch >= cp0 - hyst && pitch <= cp1 + hyst) {
            ip = last_cell_p_;
        }
    }
    if (last_cell_y_ >= 0 && last_cell_y_ < vt.yaw_cells) {
        float cy0 = vt.yaw_min + last_cell_y_ * dy;
        float cy1 = cy0 + dy;
        if (yaw >= cy0 - hyst && yaw <= cy1 + hyst) {
            iy = last_cell_y_;
        }
    }

    last_cell_p_ = ip;
    last_cell_y_ = iy;
    return ip * vt.yaw_cells + iy;
}

void ViewerRenderer::prepare_draw_items(ViewerScene& scene,
                                        const ViewerImu& imu,
                                        const OrthoBasis& basis,
                                        double elapsed_ms,
                                        bool use_fixed_point,
                                        float buf_scale,
                                        float buf_center,
                                        const ViewTableCell* active_cell,
                                        bool count_stats,
                                        std::vector<DrawItem>& out_items) {
    out_items.clear();
    const int n_prims = static_cast<int>(scene.primitives.size());
    out_items.reserve(static_cast<size_t>(n_prims));

    // Key directional light in world space (front-right-above)
    const float lx = 0.44f, ly = -0.58f, lz = 0.68f;

    const int32_t scale_q8 = static_cast<int32_t>(std::lround(static_cast<double>(buf_scale) * 256.0));
    const int32_t center_q16 = float_to_q16(buf_center);

    std::vector<uint8_t> needs_test;
    std::vector<int> order;
    if (active_cell) {
        needs_test.assign(static_cast<size_t>(n_prims), 0);
        for (int idx : active_cell->test) {
            if (idx >= 0 && idx < n_prims) needs_test[static_cast<size_t>(idx)] = 1;
        }
        order = active_cell->draw;
        for (int i = 0; i < n_prims; ++i) {
            const auto& p = scene.primitives[static_cast<size_t>(i)];
            if ((p.type == PrimitiveType::ConvexPoly && !p.backface_cull) ||
                p.type == PrimitiveType::VolumePair || p.type == PrimitiveType::PostProcLayer) {
                if (std::find(order.begin(), order.end(), i) == order.end()) order.push_back(i);
            }
        }
    } else {
        order.resize(static_cast<size_t>(n_prims));
        for (int i = 0; i < n_prims; ++i) order[static_cast<size_t>(i)] = i;
    }

    for (int i : order) {
        if (i < 0 || i >= n_prims) continue;
        auto& p = scene.primitives[static_cast<size_t>(i)];
        DrawItem item;
        item.prim_index = i;

        if (!p.visible) {
            item.culled = true;
            out_items.push_back(std::move(item));
            continue;
        }

        if (p.type == PrimitiveType::ConvexPoly) {
            if (p.vertices.size() < 3) {
                item.culled = true;
                out_items.push_back(std::move(item));
                continue;
            }

            // Determine world-space face normal
            float nx = p.nx, ny = p.ny, nz = p.nz;
            if (!p.has_normal) {
                float ax = p.vertices[1].x.value - p.vertices[0].x.value;
                float ay = p.vertices[1].y.value - p.vertices[0].y.value;
                float az = p.vertices[1].z.value - p.vertices[0].z.value;
                float bx = p.vertices[2].x.value - p.vertices[0].x.value;
                float by = p.vertices[2].y.value - p.vertices[0].y.value;
                float bz = p.vertices[2].z.value - p.vertices[0].z.value;
                nx = ay * bz - az * by;
                ny = az * bx - ax * bz;
                nz = ax * by - ay * bx;
            }
            float nlen = std::sqrt(nx * nx + ny * ny + nz * nz);
            if (nlen > 1e-6f) {
                nx /= nlen; ny /= nlen; nz /= nlen;
            } else {
                nx = 0.0f; ny = 0.0f; nz = 1.0f;
            }

            const bool do_dot_test = !active_cell || (needs_test[static_cast<size_t>(i)] != 0);
            if (p.backface_cull && do_dot_test) {
                if (count_stats) {
                    ++stats_.runtime_dot_tests;
                    p.runtime_dot_tested = true;
                }
                float dot_w = nx * basis.w.x + ny * basis.w.y + nz * basis.w.z;
                if (dot_w <= 0.001f) {
                    item.culled = true;
                    out_items.push_back(std::move(item));
                    continue;
                }
            }

            if (p.use_lighting) {
                float ndotl = std::max(0.0f, nx * lx + ny * ly + nz * lz);
                item.light_shade = 0.54f + 0.46f * ndotl;
            } else {
                item.light_shade = 1.0f;
            }

            item.poly_verts.resize(p.vertices.size());
            float depth_sum = 0.0f;
            for (size_t vi = 0; vi < p.vertices.size(); ++vi) {
                const auto& v = p.vertices[vi];
                ProjVert pv;
                if (use_fixed_point) {
                    int32_t x_q8 = static_cast<int32_t>(std::lround(v.x.value * 256.0f));
                    int32_t y_q8 = static_cast<int32_t>(std::lround(v.y.value * 256.0f));
                    int32_t z_q8 = static_cast<int32_t>(std::lround(v.z.value * 256.0f));
                    int32_t depth_q14 = 0;
                    basis.project_fixed_q14(x_q8, y_q8, z_q8, scale_q8, center_q16, center_q16,
                                            pv.sx_q16, pv.sy_q16, depth_q14);
                    pv.sx = static_cast<float>(pv.sx_q16) / static_cast<float>(kQ16One);
                    pv.sy = static_cast<float>(pv.sy_q16) / static_cast<float>(kQ16One);
                    depth_sum += static_cast<float>(depth_q14) / static_cast<float>(OrthoBasis::kQ14One);
                } else {
                    float d = 0.0f;
                    basis.project_float(v.x.value, v.y.value, v.z.value, buf_scale, buf_center, buf_center,
                                        pv.sx, pv.sy, d);
                    pv.sx_q16 = float_to_q16(pv.sx);
                    pv.sy_q16 = float_to_q16(pv.sy);
                    depth_sum += d;
                }
                transform_uv(v.u, v.v, p, pv.u, pv.v);
                pv.u_q16 = float_to_q16(pv.u);
                pv.v_q16 = float_to_q16(pv.v);
                item.poly_verts[vi] = pv;
            }
            item.depth = depth_sum / static_cast<float>(p.vertices.size()) + p.z_bias;
            if (p.pixel_cull) {
                double area = 0.0;
                for (size_t vi = 0; vi < item.poly_verts.size(); ++vi) {
                    const auto& a = item.poly_verts[vi];
                    const auto& b = item.poly_verts[(vi + 1) % item.poly_verts.size()];
                    area += static_cast<double>(a.sx) * b.sy - static_cast<double>(b.sx) * a.sy;
                }
                float full_res_area = static_cast<float>(std::fabs(area) * 0.5) *
                    (scene.world_scale * scene.world_scale) / (buf_scale * buf_scale);
                if (full_res_area < 1.0f) item.culled = true;
            }
        } else if (p.type == PrimitiveType::Bitmask1Bit) {
            float d = 0.0f;
            if (use_fixed_point) {
                int32_t x_q8 = static_cast<int32_t>(std::lround(p.pos_x.value * 256.0f));
                int32_t y_q8 = static_cast<int32_t>(std::lround(p.pos_y.value * 256.0f));
                int32_t z_q8 = static_cast<int32_t>(std::lround(p.pos_z.value * 256.0f));
                int32_t sx_q16 = 0, sy_q16 = 0, d_q14 = 0;
                basis.project_fixed_q14(x_q8, y_q8, z_q8, scale_q8, center_q16, center_q16, sx_q16, sy_q16, d_q14);
                item.anchor_sx = static_cast<float>(sx_q16) / static_cast<float>(kQ16One);
                item.anchor_sy = static_cast<float>(sy_q16) / static_cast<float>(kQ16One);
                d = static_cast<float>(d_q14) / static_cast<float>(OrthoBasis::kQ14One);
            } else {
                basis.project_float(p.pos_x.value, p.pos_y.value, p.pos_z.value, buf_scale, buf_center, buf_center,
                                    item.anchor_sx, item.anchor_sy, d);
            }
            item.depth = d + p.z_bias;

            if (p.bitmask_mode == BitmaskMode::Anim) {
                int frame = static_cast<int>(std::floor((elapsed_ms * 0.001) * static_cast<double>(p.anim_fps))) % 8;
                if (frame < 0) frame += 8;
                item.active_bit = frame;
            } else if (p.bitmask_mode == BitmaskMode::MultiView) {
                double axis_val = imu.angle_z;
                if (p.view_axis == "angle_x") axis_val = imu.angle_x;
                else if (p.view_axis == "angle_y") axis_val = imu.angle_y;
                float span = std::max(1e-3f, p.angle_max - p.angle_min);
                float t = clampf((static_cast<float>(axis_val) - p.angle_min) / span, 0.0f, 1.0f);
                float fidx = t * 7.0f;
                int b0 = std::clamp(static_cast<int>(std::floor(fidx)), 0, 7);
                int b1 = std::clamp(b0 + 1, 0, 7);
                item.active_bit = b0;
                if (p.dither_interp && b1 != b0 && (fidx - static_cast<float>(b0)) > 0.25f &&
                    (fidx - static_cast<float>(b0)) < 0.75f) {
                    item.second_bit = b1;
                }
            } else { // Volume
                item.active_bit = 7;
                float s_rx = p.slice_step_x * basis.u.x + p.slice_step_y * basis.u.y + p.slice_step_z * basis.u.z;
                float s_ry = p.slice_step_x * basis.v.x + p.slice_step_y * basis.v.y + p.slice_step_z * basis.v.z;
                item.volume_step_sx = s_rx * buf_scale;
                item.volume_step_sy = -s_ry * buf_scale;
                // Center depth around mid-slice
                float s_rz = p.slice_step_x * basis.w.x + p.slice_step_y * basis.w.y + p.slice_step_z * basis.w.z;
                item.depth += s_rz * 3.5f;
            }
        } else if (p.type == PrimitiveType::Ellipse || p.type == PrimitiveType::PostProcLayer ||
                   p.type == PrimitiveType::VolumePair) {
            float d = 0.0f;
            basis.project_float(p.pos_x.value, p.pos_y.value, p.pos_z.value, buf_scale, buf_center, buf_center,
                                item.anchor_sx, item.anchor_sy, d);
            item.depth = d + p.z_bias;
            if (p.type == PrimitiveType::Ellipse && p.has_ellipse_axes) {
                for (int axis = 0; axis < 2; ++axis) {
                    const auto& v = p.ellipse_axes[static_cast<size_t>(axis)];
                    float x = (v[0] * basis.u.x + v[1] * basis.u.y + v[2] * basis.u.z) * buf_scale;
                    float y = -(v[0] * basis.v.x + v[1] * basis.v.y + v[2] * basis.v.z) * buf_scale;
                    if (axis == 0) { item.ellipse_rx_x = x; item.ellipse_rx_y = y; }
                    else { item.ellipse_ry_x = x; item.ellipse_ry_y = y; }
                }
            }
            if (p.type == PrimitiveType::PostProcLayer) {
                item.postproc_verts.resize(p.vertices.size());
                for (size_t vi = 0; vi < p.vertices.size(); ++vi) {
                    const auto& vertex = p.vertices[vi];
                    float vertex_depth = 0.0f;
                    float imu_sx = 0.0f, imu_sy = 0.0f;
                    basis.project_float(vertex.x.value, vertex.y.value, vertex.z.value, buf_scale, buf_center, buf_center,
                                        imu_sx, imu_sy, vertex_depth);
                    const float screen_sx = buf_center + vertex.x.value * buf_scale;
                    const float screen_sy = buf_center - vertex.z.value * buf_scale;
                    const float deform = clampf(p.postproc_deform_strength, 0.0f, 1.0f);
                    item.postproc_verts[vi].sx = screen_sx + (imu_sx - screen_sx) * deform;
                    item.postproc_verts[vi].sy = screen_sy + (imu_sy - screen_sy) * deform;
                    item.postproc_verts[vi].u = vertex.u;
                    item.postproc_verts[vi].v = vertex.v;
                }
            }
            if (p.type == PrimitiveType::VolumePair) {
                for (int side = 0; side < 2; ++side) {
                    const auto& origin = p.volume_pair_origins[static_cast<size_t>(side)];
                    float ox = 0.0f, oy = 0.0f, origin_depth = 0.0f;
                    basis.project_float(origin[0], origin[1], origin[2], buf_scale, buf_center, buf_center,
                                        ox, oy, origin_depth);
                    item.volume_pair_origins[static_cast<size_t>(side)] = {ox, oy};
                }
            }
        }

        out_items.push_back(std::move(item));
    }

    // Painter's sort: back-to-front (smaller depth drawn first)
    // Skip sorting when using a precomputed view cell with dynamic_sort == false!
    if (!active_cell || active_cell->dynamic_sort ||
        std::any_of(scene.primitives.begin(), scene.primitives.end(), [](const auto& p) { return p.render_order >= 0; })) {
        std::stable_sort(out_items.begin(), out_items.end(), [&](const DrawItem& a, const DrawItem& b) {
            const auto& pa = scene.primitives[static_cast<size_t>(a.prim_index)];
            const auto& pb = scene.primitives[static_cast<size_t>(b.prim_index)];
            const int ga = pa.render_order < 0 ? 0 : 1;
            const int gb = pb.render_order < 0 ? 0 : 1;
            if (ga != gb) return ga < gb;
            if (ga && pa.render_order != pb.render_order) return pa.render_order < pb.render_order;
            if (a.culled != b.culled) return !a.culled && b.culled;
            return a.depth < b.depth;
        });
    } else if (count_stats) {
        stats_.used_precomputed_order = true;
    }
}

void ViewerRenderer::rasterize_convex_poly(TargetBuf& dst,
                                           const ViewerPrimitive& prim,
                                           const DrawItem& item,
                                           const ViewerScene& scene,
                                           const OrthoBasis& basis,
                                           bool use_fixed_point,
                                           bool force_uv_checker) {
    const int n = static_cast<int>(item.poly_verts.size());
    if (n < 3) return;

    const Texture565* tex = nullptr;
    if (force_uv_checker) {
        tex = &debug_checker_;
    } else if (prim.texture_index >= 0 && prim.texture_index < static_cast<int>(scene.textures.size())) {
        tex = &scene.textures[static_cast<size_t>(prim.texture_index)];
    }

    const uint16_t solid_col = shade_rgb565(pack_rgb565(prim.color.r, prim.color.g, prim.color.b), item.light_shade);
    const uint8_t alpha = prim.color.a;

    // Find top (min y) and bottom (max y)
    int top_idx = 0;
    int bot_idx = 0;
    for (int i = 1; i < n; ++i) {
        if (item.poly_verts[i].sy < item.poly_verts[top_idx].sy) top_idx = i;
        if (item.poly_verts[i].sy > item.poly_verts[bot_idx].sy) bot_idx = i;
    }

    const int y_start = std::max(0, static_cast<int>(std::ceil(item.poly_verts[top_idx].sy)));
    const int y_end = std::min(dst.size - 1, static_cast<int>(std::floor(item.poly_verts[bot_idx].sy)));
    if (y_start > y_end) return;

    struct EdgeWalker {
        int cur_idx = 0;
        int next_idx = 0;
        int dir = 1;
        int bot_idx = 0;
        int n = 0;
        const std::vector<ProjVert>* verts = nullptr;

        float x = 0.0f, dxdy = 0.0f;
        float u = 0.0f, dudy = 0.0f;
        float v = 0.0f, dvdy = 0.0f;
        float seg_y1 = 0.0f;

        void init(int start, int end, int step_dir, const std::vector<ProjVert>& vs) {
            cur_idx = start;
            bot_idx = end;
            dir = step_dir;
            n = static_cast<int>(vs.size());
            verts = &vs;
            seg_y1 = -1e9f;
            advance_to(static_cast<float>(start));
        }

        void setup_edge(int i0, int i1, float y) {
            const auto& a = (*verts)[i0];
            const auto& b = (*verts)[i1];
            float dy = b.sy - a.sy;
            seg_y1 = b.sy;
            if (dy > 1e-4f) {
                float inv_dy = 1.0f / dy;
                dxdy = (b.sx - a.sx) * inv_dy;
                dudy = (b.u - a.u) * inv_dy;
                dvdy = (b.v - a.v) * inv_dy;
                float pre = y - a.sy;
                x = a.sx + dxdy * pre;
                u = a.u + dudy * pre;
                v = a.v + dvdy * pre;
            } else {
                dxdy = dudy = dvdy = 0.0f;
                x = a.sx;
                u = a.u;
                v = a.v;
            }
        }

        void advance_to(float y) {
            int guard = 0;
            while (cur_idx != bot_idx && guard < n) {
                next_idx = (cur_idx + dir + n) % n;
                if ((*verts)[next_idx].sy >= y || next_idx == bot_idx) {
                    if ((*verts)[next_idx].sy >= (*verts)[cur_idx].sy - 1e-4f) {
                        setup_edge(cur_idx, next_idx, y);
                        if (seg_y1 >= y || next_idx == bot_idx) break;
                    }
                }
                cur_idx = next_idx;
                ++guard;
            }
        }

        void step_y(float y) {
            if (y > seg_y1 && cur_idx != bot_idx) {
                cur_idx = next_idx;
                advance_to(y);
            } else {
                x += dxdy;
                u += dudy;
                v += dvdy;
            }
        }
    };

    EdgeWalker wA, wB;
    wA.init(top_idx, bot_idx, +1, item.poly_verts);
    wB.init(top_idx, bot_idx, -1, item.poly_verts);

    // Position both walkers at y_start
    wA.cur_idx = top_idx; wA.advance_to(static_cast<float>(y_start));
    wB.cur_idx = top_idx; wB.advance_to(static_cast<float>(y_start));

    for (int y = y_start; y <= y_end; ++y) {
        const float fy = static_cast<float>(y);
        if (y > y_start) {
            wA.step_y(fy);
            wB.step_y(fy);
        }

        float xl = wA.x, xr = wB.x;
        float ul = wA.u, ur = wB.u;
        float vl = wA.v, vr = wB.v;
        if (xl > xr) {
            std::swap(xl, xr);
            std::swap(ul, ur);
            std::swap(vl, vr);
        }

        int x0 = static_cast<int>(std::ceil(xl));
        int x1 = static_cast<int>(std::floor(xr));
        if (dst.circle_spans) {
            x0 = std::max(x0, dst.circle_spans[y].x0);
            x1 = std::min(x1, dst.circle_spans[y].x1);
        } else {
            x0 = std::max(x0, 0);
            x1 = std::min(x1, dst.size - 1);
        }
        if (x0 > x1) continue;

        if (!tex) {
            for (int x = x0; x <= x1; ++x) {
                uint8_t pixel_alpha = alpha;
                if (prim.alpha_texture_index >= 0 && prim.alpha_texture_index < static_cast<int>(scene.textures.size())) {
                    float t = (static_cast<float>(x) - xl) / std::max(1e-5f, xr - xl);
                    float u = ul + (ur - ul) * t, v = vl + (vr - vl) * t;
                    pixel_alpha = static_cast<uint8_t>(static_cast<unsigned>(alpha) *
                        scene.textures[static_cast<size_t>(prim.alpha_texture_index)].sample_gray(u, v) / 255u);
                }
                write_target_pixel(dst, x, y, solid_col, pixel_alpha);
            }
        } else {
            float span_w = xr - xl;
            float inv_w = (span_w > 1e-4f) ? (1.0f / span_w) : 0.0f;
            float dudx = (ur - ul) * inv_w;
            float dvdx = (vr - vl) * inv_w;
            float pre_x = static_cast<float>(x0) - xl;
            float cu = ul + dudx * pre_x;
            float cv = vl + dvdx * pre_x;

            if (use_fixed_point) {
                int32_t u_q16 = float_to_q16(cu);
                int32_t v_q16 = float_to_q16(cv);
                int32_t du_q16 = float_to_q16(dudx);
                int32_t dv_q16 = float_to_q16(dvdx);
                for (int x = x0; x <= x1; ++x) {
                    float u = static_cast<float>(u_q16) / 65536.0f;
                    float v = static_cast<float>(v_q16) / 65536.0f;
                    float su = u, sv = v;
                    if (prim.parallax_strength != 0.0f && prim.height_texture_index >= 0 &&
                        prim.height_texture_index < static_cast<int>(scene.textures.size())) {
                        const auto& height = scene.textures[static_cast<size_t>(prim.height_texture_index)];
                        float h = static_cast<float>(height.sample_gray(su, sv)) / 255.0f - 0.5f;
                        float shift = clampf(prim.parallax_strength * h / std::max(0.25f, std::fabs(basis.w.y) + 0.25f),
                                             -prim.parallax_max_offset, prim.parallax_max_offset);
                        su += shift * (basis.w.x - basis.w.z);
                        sv += shift * (basis.w.z + basis.w.x);
                    }
                    uint16_t raw = tex->sample_nearest(su, sv);
                    uint16_t shaded = force_uv_checker ? raw : modulate_rgb565(raw, prim.color, item.light_shade);
                    uint8_t pixel_alpha = alpha;
                    if (prim.alpha_texture_index >= 0 && prim.alpha_texture_index < static_cast<int>(scene.textures.size())) {
                        pixel_alpha = static_cast<uint8_t>(static_cast<unsigned>(pixel_alpha) *
                            scene.textures[static_cast<size_t>(prim.alpha_texture_index)].sample_gray(su, sv) / 255u);
                    }
                    write_target_pixel(dst, x, y, shaded, pixel_alpha);
                    u_q16 += du_q16;
                    v_q16 += dv_q16;
                }
            } else {
                for (int x = x0; x <= x1; ++x) {
                    float su = cu, sv = cv;
                    if (prim.parallax_strength != 0.0f && prim.height_texture_index >= 0 &&
                        prim.height_texture_index < static_cast<int>(scene.textures.size())) {
                        const auto& height = scene.textures[static_cast<size_t>(prim.height_texture_index)];
                        float h = static_cast<float>(height.sample_gray(su, sv)) / 255.0f - 0.5f;
                        float shift = clampf(prim.parallax_strength * h / std::max(0.25f, std::fabs(basis.w.y) + 0.25f),
                                             -prim.parallax_max_offset, prim.parallax_max_offset);
                        su += shift * (basis.w.x - basis.w.z);
                        sv += shift * (basis.w.z + basis.w.x);
                    }
                    uint16_t raw = tex->sample_nearest(su, sv);
                    uint16_t shaded = force_uv_checker ? raw : modulate_rgb565(raw, prim.color, item.light_shade);
                    uint8_t pixel_alpha = alpha;
                    if (prim.alpha_texture_index >= 0 && prim.alpha_texture_index < static_cast<int>(scene.textures.size())) {
                        pixel_alpha = static_cast<uint8_t>(static_cast<unsigned>(pixel_alpha) *
                            scene.textures[static_cast<size_t>(prim.alpha_texture_index)].sample_gray(su, sv) / 255u);
                    }
                    write_target_pixel(dst, x, y, shaded, pixel_alpha);
                    cu += dudx;
                    cv += dvdx;
                }
            }
        }
    }
}

void ViewerRenderer::draw_poly_border(TargetBuf& dst, const DrawItem& item, uint16_t col565) {
    const int n = static_cast<int>(item.poly_verts.size());
    if (n < 2) return;
    for (int i = 0; i < n; ++i) {
        int j = (i + 1) % n;
        int x0 = static_cast<int>(std::lround(item.poly_verts[i].sx));
        int y0 = static_cast<int>(std::lround(item.poly_verts[i].sy));
        int x1 = static_cast<int>(std::lround(item.poly_verts[j].sx));
        int y1 = static_cast<int>(std::lround(item.poly_verts[j].sy));

        int dx = std::abs(x1 - x0), sx = (x0 < x1) ? 1 : -1;
        int dy = -std::abs(y1 - y0), sy = (y0 < y1) ? 1 : -1;
        int err = dx + dy;
        while (true) {
            write_target_pixel(dst, x0, y0, col565, 255);
            if (x0 == x1 && y0 == y1) break;
            int e2 = 2 * err;
            if (e2 >= dy) { err += dy; x0 += sx; }
            if (e2 <= dx) { err += dx; y0 += sy; }
        }
    }
}

void ViewerRenderer::draw_bitmask(TargetBuf& dst,
                                  const ViewerPrimitive& prim,
                                  const DrawItem& item,
                                  float scale_factor,
                                  bool contour_only) {
    if (prim.mask_w <= 0 || prim.mask_h <= 0 || prim.bitplanes.empty()) return;

    const float eff_scale = std::max(0.25f, prim.mask_scale * scale_factor);
    const float draw_w = static_cast<float>(prim.mask_w) * eff_scale;
    const float draw_h = static_cast<float>(prim.mask_h) * eff_scale;

    auto draw_slice = [&](int bit_idx, float cx, float cy, Rgba8 col, bool dither_even_odd) {
        if (bit_idx < 0 || bit_idx > 7) return;
        const uint8_t mask = static_cast<uint8_t>(1u << bit_idx);
        const uint16_t col565 = pack_rgb565(col.r, col.g, col.b);

        int x0 = std::max(0, static_cast<int>(std::floor(cx - draw_w * 0.5f)));
        int y0 = std::max(0, static_cast<int>(std::floor(cy - draw_h * 0.5f)));
        int x1 = std::min(dst.size - 1, static_cast<int>(std::ceil(cx + draw_w * 0.5f)));
        int y1 = std::min(dst.size - 1, static_cast<int>(std::ceil(cy + draw_h * 0.5f)));
        float inv_s = 1.0f / eff_scale;

        auto sample_bit = [&](int mx, int my) -> bool {
            if (mx < 0 || mx >= prim.mask_w || my < 0 || my >= prim.mask_h) return false;
            return (prim.bitplanes[static_cast<size_t>(my) * prim.mask_w + mx] & mask) != 0;
        };

        for (int py = y0; py <= y1; ++py) {
            int my = static_cast<int>(std::floor((static_cast<float>(py) - (cy - draw_h * 0.5f)) * inv_s));
            if (my < 0 || my >= prim.mask_h) continue;
            for (int px = x0; px <= x1; ++px) {
                if (dither_even_odd && ((px + py) & 1) == 0) continue;
                int mx = static_cast<int>(std::floor((static_cast<float>(px) - (cx - draw_w * 0.5f)) * inv_s));
                if (!sample_bit(mx, my)) continue;

                if (contour_only) {
                    // Only emit pixels on the 4-connected silhouette boundary of the mask
                    bool is_edge = !sample_bit(mx - 1, my) || !sample_bit(mx + 1, my) ||
                                   !sample_bit(mx, my - 1) || !sample_bit(mx, my + 1);
                    if (!is_edge) continue;
                    // Also check screen-space sub-texel boundary so scaled texels only outline outer border
                    int mx_l = static_cast<int>(std::floor((static_cast<float>(px - 1) - (cx - draw_w * 0.5f)) * inv_s));
                    int mx_r = static_cast<int>(std::floor((static_cast<float>(px + 1) - (cx - draw_w * 0.5f)) * inv_s));
                    int my_u = static_cast<int>(std::floor((static_cast<float>(py - 1) - (cy - draw_h * 0.5f)) * inv_s));
                    int my_d = static_cast<int>(std::floor((static_cast<float>(py + 1) - (cy - draw_h * 0.5f)) * inv_s));
                    bool screen_edge = !sample_bit(mx_l, my) || !sample_bit(mx_r, my) ||
                                       !sample_bit(mx, my_u) || !sample_bit(mx, my_d);
                    if (!screen_edge) continue;
                }

                write_target_pixel(dst, px, py, col565, col.a);
            }
        }
    };

    if (prim.bitmask_mode == BitmaskMode::Volume) {
        for (int s = 0; s < 8; ++s) {
            float offset = static_cast<float>(s) - 3.5f;
            float sx = item.anchor_sx + item.volume_step_sx * offset;
            float sy = item.anchor_sy + item.volume_step_sy * offset;
            Rgba8 col = prim.has_slice_colors ? prim.slice_colors[static_cast<size_t>(s)] : prim.color;
            draw_slice(s, sx, sy, col, false);
        }
    } else {
        draw_slice(item.active_bit, item.anchor_sx, item.anchor_sy, prim.color, false);
        if (item.second_bit >= 0 && !contour_only) {
            draw_slice(item.second_bit, item.anchor_sx, item.anchor_sy, prim.color, true);
        }
    }
}

void ViewerRenderer::draw_volume_pair(TargetBuf& dst,
                                      const ViewerPrimitive& prim,
                                      const DrawItem&,
                                      const ViewerImu& imu,
                                      const OrthoBasis& basis,
                                      float scale_factor) {
    if (prim.volume_pair_w <= 0 || prim.volume_pair_h <= 0) return;
    const float pitch_t = clampf((static_cast<float>(imu.angle_x) - prim.volume_blend_pitch_min) /
        std::max(1e-3f, prim.volume_blend_pitch_max - prim.volume_blend_pitch_min), 0.0f, 1.0f);
    const float weights[2] = {1.0f - pitch_t, pitch_t};
    const float deform = clampf(prim.volume_deform_strength, 0.0f, 1.0f);
    for (int layer = 0; layer < 8; ++layer) {
        for (int py = 0; py < dst.size; ++py) {
            std::array<float, ViewerScene::kFullSize> alpha{};
            std::array<float, ViewerScene::kFullSize> red{};
            std::array<float, ViewerScene::kFullSize> green{};
            std::array<float, ViewerScene::kFullSize> blue{};
            for (int side = 0; side < 2; ++side) {
                const auto& bits = prim.volume_pair_bits[static_cast<size_t>(side)];
                const size_t expected = static_cast<size_t>(prim.volume_pair_w) * prim.volume_pair_h;
                if (bits.size() < expected || weights[side] <= 0.0f) continue;
                const auto& n = prim.volume_pair_normals[static_cast<size_t>(side)];
                const auto& u = prim.volume_pair_u[static_cast<size_t>(side)];
                const auto& v = prim.volume_pair_v[static_cast<size_t>(side)];
                const float ux = (1.0f - deform) + deform * (u[0] * basis.u.x + u[1] * basis.u.y + u[2] * basis.u.z);
                const float uy = deform * -(u[0] * basis.v.x + u[1] * basis.v.y + u[2] * basis.v.z);
                const float vx = deform * (v[0] * basis.u.x + v[1] * basis.u.y + v[2] * basis.u.z);
                const float vy = (1.0f - deform) + deform * -(v[0] * basis.v.x + v[1] * basis.v.y + v[2] * basis.v.z);
                const float det = ux * vy - uy * vx;
                if (std::fabs(det) < 0.015f) continue;
                const auto& origin = prim.volume_pair_origins[static_cast<size_t>(side)];
                const float offset = prim.volume_pair_steps[side] * (layer - 3.5f);
                const float ox = origin[0] + n[0] * offset;
                const float oy = origin[1] + n[1] * offset;
                const float oz = origin[2] + n[2] * offset;
                float depth = 0.0f, cx = 0.0f, cy = 0.0f;
                basis.project_float(ox, oy, oz, scale_factor, dst.size * 0.5f, dst.size * 0.5f, cx, cy, depth);
                const float width = prim.volume_pair_w * prim.volume_pair_scale * scale_factor;
                const float height = prim.volume_pair_h * prim.volume_pair_scale * scale_factor;
                const Rgba8 color = prim.volume_pair_colors[static_cast<size_t>(side)];
                int x0 = std::max(0, static_cast<int>(cx - width * 0.5f - 1));
                int x1 = std::min(dst.size - 1, static_cast<int>(cx + width * 0.5f + 1));
                if (dst.circle_spans) { x0 = std::max(x0, dst.circle_spans[py].x0); x1 = std::min(x1, dst.circle_spans[py].x1); }
                for (int px = x0; px <= x1; ++px) {
                    float dx = px + 0.5f - cx;
                    float dy = cy - (py + 0.5f);
                    float pu = (dx * vy - dy * vx) / det;
                    float pv = (dy * ux - dx * uy) / det;
                    if (std::fabs(pu) > width * 0.5f || std::fabs(pv) > height * 0.5f) continue;
                    int tx = std::clamp(static_cast<int>((pu / width + 0.5f) * prim.volume_pair_w), 0, prim.volume_pair_w - 1);
                    int ty = std::clamp(static_cast<int>((0.5f - pv / height) * prim.volume_pair_h), 0, prim.volume_pair_h - 1);
                    size_t texel = static_cast<size_t>(ty) * prim.volume_pair_w + tx;
                    if (!(bits[texel] & (1u << layer))) continue;
                    float a = weights[side] * color.a / 255.0f;
                    alpha[static_cast<size_t>(px)] += a;
                    red[static_cast<size_t>(px)] += a * color.r;
                    green[static_cast<size_t>(px)] += a * color.g;
                    blue[static_cast<size_t>(px)] += a * color.b;
                }
            }
            for (int px = 0; px < dst.size; ++px) {
                float a = std::min(1.0f, alpha[static_cast<size_t>(px)]);
                if (a <= 0.0f) continue;
                float inv = 1.0f / std::max(1e-6f, alpha[static_cast<size_t>(px)]);
                Rgba8 color{static_cast<uint8_t>(red[static_cast<size_t>(px)] * inv),
                            static_cast<uint8_t>(green[static_cast<size_t>(px)] * inv),
                            static_cast<uint8_t>(blue[static_cast<size_t>(px)] * inv),
                            static_cast<uint8_t>(a * 255.0f)};
                write_target_pixel(dst, px, py, pack_rgb565(color.r, color.g, color.b), color.a);
            }
        }
    }
}

void ViewerRenderer::draw_postproc_layer(TargetBuf& dst,
                                         const ViewerPrimitive& prim,
                                         const DrawItem& item,
                                         const ViewerScene& scene,
                                         const OrthoBasis& basis,
                                         float scale_factor) {
    if (item.postproc_verts.size() < 3) return;
    const int n = static_cast<int>(item.postproc_verts.size());
    const int layers = std::max(1, prim.postproc_layers);
    const Texture565* tex = prim.texture_index >= 0 && prim.texture_index < static_cast<int>(scene.textures.size())
        ? &scene.textures[static_cast<size_t>(prim.texture_index)] : nullptr;
    std::vector<uint8_t> coverage(static_cast<size_t>(dst.size) * dst.size, 0);
    std::vector<uint16_t> source(coverage.size(), 0);
    for (int layer = 0; layer < layers; ++layer) {
        std::fill(coverage.begin(), coverage.end(), 0);
        std::fill(source.begin(), source.end(), 0);
        float zoff = (layer - (layers - 1) * 0.5f) * prim.postproc_spacing * scale_factor;
        std::vector<ProjVert> verts = item.postproc_verts;
        for (auto& v : verts) {
            v.sx += zoff * basis.u.z;
            v.sy -= zoff * basis.v.z;
        }
        int top = 0, bottom = 0;
        for (int i = 1; i < n; ++i) {
            if (verts[static_cast<size_t>(i)].sy < verts[static_cast<size_t>(top)].sy) top = i;
            if (verts[static_cast<size_t>(i)].sy > verts[static_cast<size_t>(bottom)].sy) bottom = i;
        }
        int y0 = std::max(0, static_cast<int>(std::ceil(verts[static_cast<size_t>(top)].sy)));
        int y1 = std::min(dst.size - 1, static_cast<int>(std::floor(verts[static_cast<size_t>(bottom)].sy)));
        for (int y = y0; y <= y1; ++y) {
            std::vector<ProjVert> hits;
            for (int i = 0; i < n; ++i) {
                const auto& a = verts[static_cast<size_t>(i)];
                const auto& b = verts[static_cast<size_t>((i + 1) % n)];
                if ((a.sy <= y && b.sy > y) || (b.sy <= y && a.sy > y)) {
                    float t = (static_cast<float>(y) - a.sy) / (b.sy - a.sy);
                    ProjVert h;
                    h.sx = a.sx + t * (b.sx - a.sx);
                    h.u = a.u + t * (b.u - a.u);
                    h.v = a.v + t * (b.v - a.v);
                    hits.push_back(h);
                }
            }
            if (hits.size() < 2) continue;
            auto left = hits[0], right = hits[1];
            if (left.sx > right.sx) std::swap(left, right);
            int x0 = std::max(0, static_cast<int>(std::ceil(left.sx)));
            int x1 = std::min(dst.size - 1, static_cast<int>(std::floor(right.sx)));
            if (dst.circle_spans) { x0 = std::max(x0, dst.circle_spans[y].x0); x1 = std::min(x1, dst.circle_spans[y].x1); }
            for (int x = x0; x <= x1; ++x) {
                float t = right.sx > left.sx ? (x - left.sx) / (right.sx - left.sx) : 0.0f;
                float u = left.u + t * (right.u - left.u), v = left.v + t * (right.v - left.v);
                float sample_u = u, sample_v = v;
                uint8_t pixel_alpha = prim.color.a;
                if (prim.height_texture_index >= 0 && prim.height_texture_index < static_cast<int>(scene.textures.size()) &&
                    prim.parallax_strength != 0.0f) {
                    const auto& height = scene.textures[static_cast<size_t>(prim.height_texture_index)];
                    float h = static_cast<float>(height.sample_gray(u, v)) / 255.0f - 0.5f;
                    float shift = clampf(prim.parallax_strength * h, -prim.parallax_max_offset, prim.parallax_max_offset);
                    sample_u += shift;
                    sample_v += shift;
                }
                uint16_t raw = tex ? tex->sample_nearest(sample_u, sample_v)
                                   : pack_rgb565(prim.color.r, prim.color.g, prim.color.b);
                uint8_t r, g, b; unpack_rgb565(raw, r, g, b);
                r = static_cast<uint8_t>(static_cast<unsigned>(r) * prim.color.r / 255u);
                g = static_cast<uint8_t>(static_cast<unsigned>(g) * prim.color.g / 255u);
                b = static_cast<uint8_t>(static_cast<unsigned>(b) * prim.color.b / 255u);
                if (prim.alpha_texture_index >= 0 && prim.alpha_texture_index < static_cast<int>(scene.textures.size())) {
                    pixel_alpha = static_cast<uint8_t>(static_cast<unsigned>(pixel_alpha) *
                        scene.textures[static_cast<size_t>(prim.alpha_texture_index)].sample_gray(sample_u, sample_v) / 255u);
                }
                source[static_cast<size_t>(y) * dst.size + x] = pack_rgb565(r, g, b);
                coverage[static_cast<size_t>(y) * dst.size + x] = pixel_alpha;
            }
        }
        for (int y = 0; y < dst.size; ++y) for (int x = 0; x < dst.size; ++x) {
            size_t index = static_cast<size_t>(y) * dst.size + x;
            if (!coverage[index]) continue;
            uint8_t dr, dg, db, sr, sg, sb;
            unpack_rgb565(dst.color[index], dr, dg, db);
            unpack_rgb565(source[index], sr, sg, sb);
            uint16_t blended = source[index];
            switch (prim.postproc_blend) {
                case PostProcBlend::Screen:
                    blended = pack_rgb565(static_cast<uint8_t>(255 - (255 - dr) * (255 - sr) / 255),
                                          static_cast<uint8_t>(255 - (255 - dg) * (255 - sg) / 255),
                                          static_cast<uint8_t>(255 - (255 - db) * (255 - sb) / 255));
                    break;
                case PostProcBlend::Add:
                    blended = pack_rgb565(static_cast<uint8_t>(std::min(255, dr + sr)),
                                          static_cast<uint8_t>(std::min(255, dg + sg)),
                                          static_cast<uint8_t>(std::min(255, db + sb)));
                    break;
                case PostProcBlend::Multiply:
                    blended = pack_rgb565(static_cast<uint8_t>(dr * sr / 255),
                                          static_cast<uint8_t>(dg * sg / 255),
                                          static_cast<uint8_t>(db * sb / 255));
                    break;
                case PostProcBlend::Alpha:
                    break;
            }
            dst.color[index] = blend_rgb565_alpha(dst.color[index], blended, coverage[index]);
            if (dst.pixel_counter) ++(*dst.pixel_counter);
        }
    }
}

void ViewerRenderer::draw_ellipse(TargetBuf& dst,
                                  const ViewerPrimitive& prim,
                                  const DrawItem& item,
                                  float scale_factor,
                                  bool border_only) {
    const bool oriented = prim.has_ellipse_axes;
    float rx = std::max(0.5f, prim.rx * scale_factor);
    float ry = std::max(0.5f, prim.ry * scale_factor);
    float ex = oriented ? std::hypot(item.ellipse_rx_x, item.ellipse_ry_x) : rx;
    float ey = oriented ? std::hypot(item.ellipse_rx_y, item.ellipse_ry_y) : ry;
    int x0 = std::max(0, static_cast<int>(std::floor(item.anchor_sx - ex - 1.0f)));
    int y0 = std::max(0, static_cast<int>(std::floor(item.anchor_sy - ey - 1.0f)));
    int x1 = std::min(dst.size - 1, static_cast<int>(std::ceil(item.anchor_sx + ex + 1.0f)));
    int y1 = std::min(dst.size - 1, static_cast<int>(std::ceil(item.anchor_sy + ey + 1.0f)));

    uint16_t fill565 = pack_rgb565(prim.color.r, prim.color.g, prim.color.b);
    uint16_t bdr565 = pack_rgb565(prim.border_color.r, prim.border_color.g, prim.border_color.b);
    float inv_rx2 = 1.0f / (rx * rx);
    float inv_ry2 = 1.0f / (ry * ry);
    float det = item.ellipse_rx_x * item.ellipse_ry_y - item.ellipse_rx_y * item.ellipse_ry_x;

    for (int y = y0; y <= y1; ++y) {
        float dy = static_cast<float>(y) - item.anchor_sy;
        float dy2 = dy * dy * inv_ry2;
        for (int x = x0; x <= x1; ++x) {
            float dx = static_cast<float>(x) - item.anchor_sx;
            float q;
            if (oriented) {
                if (std::fabs(det) < 1e-5f) continue;
                float a = (dx * item.ellipse_ry_y - dy * item.ellipse_ry_x) / det;
                float b = (dy * item.ellipse_rx_x - dx * item.ellipse_rx_y) / det;
                q = a * a + b * b;
            } else {
                q = dx * dx * inv_rx2 + dy2;
            }
            if (border_only) {
                if (q >= 0.88f && q <= 1.08f) {
                    write_target_pixel(dst, x, y, bdr565, 255);
                }
            } else if (q <= 1.0f) {
                write_target_pixel(dst, x, y, fill565, prim.color.a);
            }
        }
    }
}

void ViewerRenderer::render(ViewerScene& scene,
                            const ViewerImu& imu,
                            double elapsed_ms,
                            PipelineMode mode,
                            DebugOverlay overlay,
                            bool use_fixed_point,
                            int selected_idx,
                            bool use_view_table) {
    auto t0 = std::chrono::steady_clock::now();
    stats_ = RenderStats{};
    stats_.total_primitives = static_cast<int>(scene.primitives.size());

    const OrthoBasis basis = imu.compute_ortho_basis();
    const uint16_t bg565 = pack_rgb565(scene.bg_r, scene.bg_g, scene.bg_b);
    const bool force_checker = (overlay == DebugOverlay::UvChecker);

    const ViewTableCell* active_cell = nullptr;
    if (use_view_table && scene.view_table.valid()) {
        int cid = lookup_view_cell(scene.view_table, imu.angle_x, imu.angle_z);
        if (cid >= 0) {
            active_cell = &scene.view_table.cells[static_cast<size_t>(cid)];
            stats_.used_view_table = true;
            stats_.active_view_cell = cid;
        }
    }

    for (auto& pr : scene.primitives) {
        pr.runtime_table_culled = (active_cell != nullptr);
        pr.runtime_dot_tested = false;
        pr.runtime_culled = (active_cell != nullptr);
        pr.runtime_bbox_x0 = 0; pr.runtime_bbox_y0 = 0;
        pr.runtime_bbox_x1 = -1; pr.runtime_bbox_y1 = -1;
    }

    constexpr float kFastRatio = static_cast<float>(kFastSize) / static_cast<float>(kFullSize);
    const float scale116 = scene.world_scale * kFastRatio;
    const float center116 = static_cast<float>(kFastSize) * 0.5f;
    const float scale466 = scene.world_scale;
    const float center466 = static_cast<float>(kFullSize) * 0.5f;

    std::vector<DrawItem> items_116;
    std::vector<DrawItem> items_466;
    prepare_draw_items(scene, imu, basis, elapsed_ms, use_fixed_point, scale466, center466, active_cell, true, items_466);

    // Update per-primitive runtime telemetry from 466 items
    for (const auto& it : items_466) {
        auto& pr = scene.primitives[static_cast<size_t>(it.prim_index)];
        pr.runtime_table_culled = false;
        pr.runtime_culled = pr.type == PrimitiveType::PostProcLayer && pr.visible ? false : it.culled;
        pr.runtime_depth = it.depth;
        pr.runtime_active_bit = it.active_bit;
        if (it.culled) {
            pr.runtime_bbox_x0 = 0; pr.runtime_bbox_y0 = 0;
            pr.runtime_bbox_x1 = -1; pr.runtime_bbox_y1 = -1;
        } else if (pr.type == PrimitiveType::ConvexPoly && !it.poly_verts.empty()) {
            float x0 = it.poly_verts[0].sx, x1 = x0;
            float y0 = it.poly_verts[0].sy, y1 = y0;
            for (const auto& pv : it.poly_verts) {
                x0 = std::min(x0, pv.sx); x1 = std::max(x1, pv.sx);
                y0 = std::min(y0, pv.sy); y1 = std::max(y1, pv.sy);
            }
            pr.runtime_bbox_x0 = static_cast<int>(std::floor(x0));
            pr.runtime_bbox_y0 = static_cast<int>(std::floor(y0));
            pr.runtime_bbox_x1 = static_cast<int>(std::ceil(x1));
            pr.runtime_bbox_y1 = static_cast<int>(std::ceil(y1));
        } else if (pr.type == PrimitiveType::Bitmask1Bit) {
            float hw = static_cast<float>(pr.mask_w) * pr.mask_scale * scale466 * 0.5f;
            float hh = static_cast<float>(pr.mask_h) * pr.mask_scale * scale466 * 0.5f;
            pr.runtime_bbox_x0 = static_cast<int>(std::floor(it.anchor_sx - hw));
            pr.runtime_bbox_y0 = static_cast<int>(std::floor(it.anchor_sy - hh));
            pr.runtime_bbox_x1 = static_cast<int>(std::ceil(it.anchor_sx + hw));
            pr.runtime_bbox_y1 = static_cast<int>(std::ceil(it.anchor_sy + hh));
        } else {
            pr.runtime_bbox_x0 = static_cast<int>(std::floor(it.anchor_sx - pr.rx * scale466));
            pr.runtime_bbox_y0 = static_cast<int>(std::floor(it.anchor_sy - pr.ry * scale466));
            pr.runtime_bbox_x1 = static_cast<int>(std::ceil(it.anchor_sx + pr.rx * scale466));
            pr.runtime_bbox_y1 = static_cast<int>(std::ceil(it.anchor_sy + pr.ry * scale466));
        }
    }

    for (const auto& pr : scene.primitives) {
        if (pr.runtime_culled) ++stats_.culled_primitives;
    }

    const bool force_native = std::any_of(scene.primitives.begin(), scene.primitives.end(), [](const auto& p) {
        return p.type == PrimitiveType::VolumePair || p.type == PrimitiveType::PostProcLayer;
    });
    if (mode == PipelineMode::Full_466_Native || force_native) {
        TargetBuf buf466{
            kFullSize, fb466_.data(), overdraw466_.data(), detail_mask466_.data(),
            circle_spans_.data(), &stats_.phase2_detail_pixels, false
        };
        clear_target(buf466, bg565);

        for (const auto& it : items_466) {
            if (it.culled) continue;
            const auto& pr = scene.primitives[static_cast<size_t>(it.prim_index)];
            if (pr.type == PrimitiveType::ConvexPoly) {
                rasterize_convex_poly(buf466, pr, it, scene, basis, use_fixed_point, force_checker);
                if (pr.draw_border) {
                    draw_poly_border(buf466, it, pack_rgb565(pr.border_color.r, pr.border_color.g, pr.border_color.b));
                }
            } else if (pr.type == PrimitiveType::VolumePair) {
                draw_volume_pair(buf466, pr, it, imu, basis, scale466);
            } else if (pr.type == PrimitiveType::PostProcLayer) {
                draw_postproc_layer(buf466, pr, it, scene, basis, scale466);
            } else {
                draw_ellipse(buf466, pr, it, scale466, false);
                if (pr.draw_border) draw_ellipse(buf466, pr, it, scale466, true);
            }
        }
        stats_.phase1_pixels = stats_.phase2_detail_pixels;
        stats_.phase2_detail_pixels = 0;
    } else {
        // Phase 1: Fast 116x116 fill
        prepare_draw_items(scene, imu, basis, elapsed_ms, use_fixed_point, scale116, center116, active_cell, false, items_116);
        TargetBuf buf116{
            kFastSize, fb116_.data(), overdraw116_.data(), nullptr,
            nullptr, &stats_.phase1_pixels, false
        };
        clear_target(buf116, bg565);

        for (const auto& it : items_116) {
            if (it.culled) continue;
            const auto& pr = scene.primitives[static_cast<size_t>(it.prim_index)];
            if (pr.type == PrimitiveType::ConvexPoly) {
                rasterize_convex_poly(buf116, pr, it, scene, basis, use_fixed_point, force_checker);
            } else if (pr.type == PrimitiveType::Bitmask1Bit) {
                draw_bitmask(buf116, pr, it, scale116, false);
            } else {
                draw_ellipse(buf116, pr, it, scale116, false);
            }
        }

        // Nearest-neighbor 4x upscale into 466x466
        upscale_116_to_466(bg565);

        // Phase 2: 466x466 Detail Pass (only edges / selected textured faces / 1-bit contours)
        if (mode == PipelineMode::Hybrid_116_Plus_Detail) {
            TargetBuf buf466{
                kFullSize, fb466_.data(), overdraw466_.data(), detail_mask466_.data(),
                circle_spans_.data(), &stats_.phase2_detail_pixels, true
            };
            for (const auto& it : items_466) {
                if (it.culled) continue;
                const auto& pr = scene.primitives[static_cast<size_t>(it.prim_index)];
                if (pr.type == PrimitiveType::ConvexPoly) {
                    if (pr.detail_pass && (pr.texture_index >= 0 || force_checker)) {
                        rasterize_convex_poly(buf466, pr, it, scene, basis, use_fixed_point, force_checker);
                    }
                    if (pr.draw_border) {
                        draw_poly_border(buf466, it, pack_rgb565(pr.border_color.r, pr.border_color.g, pr.border_color.b));
                    }
                } else if (pr.type == PrimitiveType::Bitmask1Bit && pr.detail_pass) {
                    draw_bitmask(buf466, pr, it, scale466, true);
                } else if (pr.type == PrimitiveType::Ellipse && pr.draw_border) {
                    draw_ellipse(buf466, pr, it, scale466, true);
                }
            }
        }
    }

    // Compute overdraw & detail percentage inside the circular 466x466 display
    uint64_t od_sum = 0;
    int od_max = 0;
    int circle_pixels = 0;
    for (int y = 0; y < kFullSize; ++y) {
        const auto sp = circle_spans_[y];
        for (int x = sp.x0; x <= sp.x1; ++x) {
            ++circle_pixels;
            int od = overdraw466_[static_cast<size_t>(y) * kFullSize + x];
            od_sum += static_cast<uint64_t>(od);
            if (od > od_max) od_max = od;
        }
    }
    stats_.avg_overdraw = (circle_pixels > 0) ? (static_cast<float>(od_sum) / static_cast<float>(circle_pixels)) : 0.0f;
    stats_.max_overdraw = od_max;
    stats_.detail_screen_pct = (circle_pixels > 0)
        ? (100.0f * static_cast<float>(stats_.phase2_detail_pixels) / static_cast<float>(circle_pixels))
        : 0.0f;

    build_preview(scene, items_466, overlay, selected_idx);

    auto t1 = std::chrono::steady_clock::now();
    stats_.render_ms = std::chrono::duration<float, std::milli>(t1 - t0).count();
}

void ViewerRenderer::build_preview(const ViewerScene& scene,
                                   const std::vector<DrawItem>& items_466,
                                   DebugOverlay overlay,
                                   int selected_idx) {
    for (int i = 0; i < kFullSize * kFullSize; ++i) {
        uint8_t mask = circle_edge_alpha_[i];
        if (mask == 0) {
            preview32_[i] = 0x00000000u;
            continue;
        }
        uint8_t r, g, b;
        unpack_rgb565(fb466_[i], r, g, b);

        if (overlay == DebugOverlay::DetailPassMask) {
            if (detail_mask466_[i]) {
                r = 40; g = 245; b = 255;
            } else {
                r = static_cast<uint8_t>(r / 3);
                g = static_cast<uint8_t>(g / 3);
                b = static_cast<uint8_t>(b / 3);
            }
        } else if (overlay == DebugOverlay::OverdrawHeatmap) {
            uint8_t od = overdraw466_[i];
            if (od == 0) { r = 10; g = 14; b = 22; }
            else if (od == 1) { r = 36; g = 112; b = 220; }
            else if (od == 2) { r = 56; g = 196; b = 108; }
            else if (od == 3) { r = 240; g = 196; b = 52; }
            else { r = 242; g = 68; b = 64; }
        }

        preview32_[i] = (static_cast<uint32_t>(mask) << 24) |
                        (static_cast<uint32_t>(r) << 16) |
                        (static_cast<uint32_t>(g) << 8) |
                        static_cast<uint32_t>(b);
    }

    if (overlay == DebugOverlay::WireframeBounds) {
        for (const auto& it : items_466) {
            if (it.culled) continue;
            const bool is_sel = (it.prim_index == selected_idx);
            const uint32_t line_col = is_sel ? 0xFFFFD84Au : 0xFF64D8FFu;
            const auto& pr = scene.primitives[static_cast<size_t>(it.prim_index)];
            if (pr.type == PrimitiveType::ConvexPoly && it.poly_verts.size() >= 2) {
                for (size_t k = 0; k < it.poly_verts.size(); ++k) {
                    size_t nxt = (k + 1) % it.poly_verts.size();
                    draw_preview_line(static_cast<int>(std::lround(it.poly_verts[k].sx)),
                                      static_cast<int>(std::lround(it.poly_verts[k].sy)),
                                      static_cast<int>(std::lround(it.poly_verts[nxt].sx)),
                                      static_cast<int>(std::lround(it.poly_verts[nxt].sy)),
                                      line_col);
                }
            } else {
                draw_preview_rect(pr.runtime_bbox_x0, pr.runtime_bbox_y0,
                                  pr.runtime_bbox_x1, pr.runtime_bbox_y1, line_col);
            }
        }
    } else if (selected_idx >= 0 && selected_idx < static_cast<int>(scene.primitives.size())) {
        const auto& pr = scene.primitives[static_cast<size_t>(selected_idx)];
        if (!pr.runtime_culled && pr.runtime_bbox_x1 >= pr.runtime_bbox_x0) {
            draw_preview_rect(pr.runtime_bbox_x0, pr.runtime_bbox_y0,
                              pr.runtime_bbox_x1, pr.runtime_bbox_y1, 0xFFFFD84Au);
        }
    }
}

void ViewerRenderer::draw_preview_line(int x0, int y0, int x1, int y1, uint32_t argb) {
    int dx = std::abs(x1 - x0), sx = (x0 < x1) ? 1 : -1;
    int dy = -std::abs(y1 - y0), sy = (y0 < y1) ? 1 : -1;
    int err = dx + dy;
    while (true) {
        if (y0 >= 0 && y0 < kFullSize) {
            const auto sp = circle_spans_[y0];
            if (x0 >= sp.x0 && x0 <= sp.x1) {
                preview32_[static_cast<size_t>(y0) * kFullSize + x0] = argb;
            }
        }
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

void ViewerRenderer::draw_preview_rect(int x0, int y0, int x1, int y1, uint32_t argb) {
    draw_preview_line(x0, y0, x1, y0, argb);
    draw_preview_line(x1, y0, x1, y1, argb);
    draw_preview_line(x1, y1, x0, y1, argb);
    draw_preview_line(x0, y1, x0, y0, argb);
}

int ViewerRenderer::hit_test(const ViewerScene& scene, float px466, float py466) const {
    int best = -1;
    float best_depth = -1e9f;
    for (int i = 0; i < static_cast<int>(scene.primitives.size()); ++i) {
        const auto& p = scene.primitives[static_cast<size_t>(i)];
        if (!p.visible || p.runtime_culled) continue;
        if (px466 >= p.runtime_bbox_x0 && px466 <= p.runtime_bbox_x1 &&
            py466 >= p.runtime_bbox_y0 && py466 <= p.runtime_bbox_y1) {
            if (p.runtime_depth >= best_depth) {
                best_depth = p.runtime_depth;
                best = i;
            }
        }
    }
    return best;
}

} // namespace pollux
