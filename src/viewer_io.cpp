#include "viewer_io.hpp"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace pollux {

namespace {

inline std::filesystem::path utf8_to_path(const std::string& utf8_str) {
    return std::filesystem::path(
        std::u8string(reinterpret_cast<const char8_t*>(utf8_str.data()), utf8_str.size()));
}

inline std::string path_to_utf8(const std::filesystem::path& p) {
    std::u8string u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

inline uint8_t clamp_u8_int(int v) {
    return static_cast<uint8_t>(std::clamp(v, 0, 255));
}

inline uint32_t hash2d(int x, int y, uint32_t seed) {
    uint32_t h = static_cast<uint32_t>(x) * 374761393u +
                 static_cast<uint32_t>(y) * 668265263u + seed * 1442695041u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

std::string to_lower_ascii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

bool parse_rgba(const YAML::Node& node, Rgba8& out) {
    if (!node || !node.IsSequence() || node.size() < 3) return false;
    out.r = clamp_u8_int(node[0].as<int>(out.r));
    out.g = clamp_u8_int(node[1].as<int>(out.g));
    out.b = clamp_u8_int(node[2].as<int>(out.b));
    out.a = (node.size() >= 4) ? clamp_u8_int(node[3].as<int>(255)) : 255;
    return true;
}

bool decode_hex_bytes(const std::string& hex_str, std::vector<uint8_t>& out_bytes) {
    std::string clean;
    clean.reserve(hex_str.size());
    for (char c : hex_str) {
        if (std::isxdigit(static_cast<unsigned char>(c))) {
            clean.push_back(c);
        }
    }
    if (clean.empty() || (clean.size() % 2) != 0) return false;
    out_bytes.clear();
    out_bytes.reserve(clean.size() / 2);
    auto hex_val = [](char c) -> uint8_t {
        if (c >= '0' && c <= '9') return static_cast<uint8_t>(c - '0');
        if (c >= 'a' && c <= 'f') return static_cast<uint8_t>(10 + (c - 'a'));
        return static_cast<uint8_t>(10 + (c - 'A'));
    };
    for (size_t i = 0; i < clean.size(); i += 2) {
        uint8_t b = static_cast<uint8_t>((hex_val(clean[i]) << 4) | hex_val(clean[i + 1]));
        out_bytes.push_back(b);
    }
    return true;
}

void parse_scalar_expr(const YAML::Node& node, const char* val_key, const char* expr_key,
                       AnimScalar& out, float fallback) {
    float v = fallback;
    if (node[val_key]) v = node[val_key].as<float>(fallback);
    std::string ex;
    if (node[expr_key]) ex = node[expr_key].as<std::string>("");
    out.set(v, ex);
}

void make_quad_verts(ViewerPrimitive& p,
                     const float pts[4][3],
                     const float uvs[4][2]) {
    p.vertices.resize(4);
    for (int i = 0; i < 4; ++i) {
        p.vertices[i].x.set(pts[i][0]);
        p.vertices[i].y.set(pts[i][1]);
        p.vertices[i].z.set(pts[i][2]);
        p.vertices[i].u = uvs[i][0];
        p.vertices[i].v = uvs[i][1];
    }
}

void add_prism_face(ViewerScene& sc,
                    int& next_id,
                    const std::string& name,
                    const float p0[3], const float p1[3],
                    const float p2[3], const float p3[3],
                    Rgba8 color,
                    const std::string& tex_id,
                    bool draw_border,
                    bool detail_pass) {
    ViewerPrimitive f;
    f.id = next_id++;
    f.name = name;
    f.type = PrimitiveType::ConvexPoly;
    f.color = color;
    f.texture_id = tex_id;
    f.draw_border = draw_border;
    f.border_color = {22, 26, 32, 255};
    f.detail_pass = detail_pass;
    f.backface_cull = true;
    f.use_lighting = true;

    const float pts[4][3] = {
        {p0[0], p0[1], p0[2]},
        {p1[0], p1[1], p1[2]},
        {p2[0], p2[1], p2[2]},
        {p3[0], p3[1], p3[2]},
    };
    const float uvs[4][2] = {{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}};
    make_quad_verts(f, pts, uvs);
    sc.primitives.push_back(std::move(f));
}

} // namespace

Texture565 make_procedural_texture(const std::string& id, const std::string& kind, int size) {
    size = std::clamp(size, 4, 256);
    Texture565 tex;
    tex.id = id;
    tex.w = size;
    tex.h = size;
    tex.pixels.resize(static_cast<size_t>(size) * static_cast<size_t>(size));
    tex.source_info = "procedural:" + kind;

    std::string k = to_lower_ascii(kind);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            uint8_t r = 200, g = 200, b = 200;
            uint32_t rnd = hash2d(x, y, 77);
            int jitter = static_cast<int>(rnd % 21u) - 10;

            if (k == "checker") {
                bool cell = (((x * 4) / size) + ((y * 4) / size)) % 2 == 0;
                r = cell ? 235 : 58;
                g = cell ? 235 : 68;
                b = cell ? 235 : 88;
            } else if (k == "ceramic") {
                // Glazed celadon/slate ceramic with subtle speckled rim band
                int band = (y < size / 6) ? 18 : 0;
                int speckle = ((rnd % 29u) == 0) ? -28 : ((rnd % 17u) == 0 ? 12 : 0);
                r = clamp_u8_int(184 + band + jitter / 2 + speckle);
                g = clamp_u8_int(196 + band + jitter / 2 + speckle);
                b = clamp_u8_int(202 + band + jitter / 2 + speckle);
            } else if (k == "bark") {
                // Vertical gnarled bonsai bark ridges
                float wave = std::sin(static_cast<float>(x) * 0.75f + std::sin(static_cast<float>(y) * 0.35f) * 1.6f);
                int ridge = static_cast<int>(wave * 18.0f);
                r = clamp_u8_int(108 + ridge + jitter);
                g = clamp_u8_int(76 + ridge + jitter / 2);
                b = clamp_u8_int(56 + ridge / 2 + jitter / 2);
            } else if (k == "wood") {
                float grain = std::sin(static_cast<float>(y) * 0.65f + static_cast<float>(x) * 0.12f);
                int gdelta = static_cast<int>(grain * 16.0f);
                r = clamp_u8_int(156 + gdelta + jitter / 2);
                g = clamp_u8_int(112 + gdelta + jitter / 2);
                b = clamp_u8_int(72 + gdelta / 2 + jitter / 2);
            } else if (k == "soil") {
                int pebble = ((rnd % 11u) == 0) ? 24 : (((rnd % 7u) == 0) ? -18 : 0);
                r = clamp_u8_int(74 + pebble + jitter);
                g = clamp_u8_int(56 + pebble + jitter);
                b = clamp_u8_int(42 + pebble + jitter / 2);
            } else if (k == "moss") {
                int tuft = ((rnd % 5u) == 0) ? 22 : (((rnd % 9u) == 0) ? -20 : 0);
                r = clamp_u8_int(72 + tuft + jitter / 2);
                g = clamp_u8_int(142 + tuft + jitter);
                b = clamp_u8_int(64 + tuft / 2 + jitter / 2);
            } else if (k == "water") {
                float ripple = std::sin(static_cast<float>(x + y) * 0.45f) * 18.0f;
                int wv = static_cast<int>(ripple);
                r = clamp_u8_int(46 + wv / 2);
                g = clamp_u8_int(148 + wv + jitter / 2);
                b = clamp_u8_int(212 + wv + jitter / 2);
            } else {
                r = clamp_u8_int(180 + jitter);
                g = clamp_u8_int(180 + jitter);
                b = clamp_u8_int(180 + jitter);
            }

            tex.pixels[static_cast<size_t>(y) * static_cast<size_t>(size) + static_cast<size_t>(x)] =
                pack_rgb565(r, g, b);
        }
    }
    return tex;
}

bool load_texture_file(const std::string& id, const std::string& filepath, Texture565& out_tex, std::string& out_error, bool grayscale) {
    std::filesystem::path fp = utf8_to_path(filepath);
    std::ifstream ifs(fp, std::ios::binary);
    if (!ifs) {
        out_error = "Cannot open texture file: " + filepath;
        return false;
    }
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    if (data.size() < 12) {
        out_error = "Texture file too small: " + filepath;
        return false;
    }

    // 24-bit uncompressed BMP
    if (data[0] == 'B' && data[1] == 'M' && data.size() >= 54) {
        auto rd_u32 = [&](size_t off) -> uint32_t {
            return static_cast<uint32_t>(data[off]) |
                   (static_cast<uint32_t>(data[off + 1]) << 8) |
                   (static_cast<uint32_t>(data[off + 2]) << 16) |
                   (static_cast<uint32_t>(data[off + 3]) << 24);
        };
        auto rd_i32 = [&](size_t off) -> int32_t {
            return static_cast<int32_t>(rd_u32(off));
        };
        auto rd_u16 = [&](size_t off) -> uint16_t {
            return static_cast<uint16_t>(data[off]) |
                   static_cast<uint16_t>(data[off + 1] << 8);
        };

        uint32_t pixel_offset = rd_u32(10);
        int32_t w = rd_i32(18);
        int32_t h_raw = rd_i32(22);
        uint16_t bpp = rd_u16(28);
        uint32_t comp = rd_u32(30);
        bool top_down = (h_raw < 0);
        int32_t h = std::abs(h_raw);

        if (w <= 0 || h <= 0 || w > 1024 || h > 1024 || bpp != 24 || comp != 0) {
            out_error = "Unsupported BMP (need uncompressed 24-bit <=1024px): " + filepath;
            return false;
        }
        size_t stride = ((static_cast<size_t>(w) * 3u + 3u) / 4u) * 4u;
        if (static_cast<size_t>(pixel_offset) + stride * static_cast<size_t>(h) > data.size()) {
            out_error = "Truncated BMP pixel data: " + filepath;
            return false;
        }

        out_tex.id = id;
        out_tex.w = w;
        out_tex.h = h;
        out_tex.grayscale = grayscale;
        if (grayscale) out_tex.gray_pixels.resize(static_cast<size_t>(w) * static_cast<size_t>(h));
        else out_tex.pixels.resize(static_cast<size_t>(w) * static_cast<size_t>(h));
        out_tex.source_info = "bmp:" + path_to_utf8(fp.filename());
        for (int y = 0; y < h; ++y) {
            int src_y = top_down ? y : (h - 1 - y);
            const uint8_t* row = data.data() + pixel_offset + static_cast<size_t>(src_y) * stride;
            for (int x = 0; x < w; ++x) {
                uint8_t b = row[x * 3 + 0];
                uint8_t g = row[x * 3 + 1];
                uint8_t r = row[x * 3 + 2];
                size_t index = static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x);
                if (grayscale) out_tex.gray_pixels[index] = static_cast<uint8_t>((r * 77 + g * 150 + b * 29) >> 8);
                else out_tex.pixels[index] = pack_rgb565(r, g, b);
            }
        }
        return true;
    }

    // Binary P6 PPM
    if (data[0] == 'P' && data[1] == '6') {
        size_t pos = 2;
        auto next_tok = [&]() -> std::string {
            while (pos < data.size()) {
                if (data[pos] == '#') {
                    while (pos < data.size() && data[pos] != '\n') ++pos;
                } else if (std::isspace(data[pos])) {
                    ++pos;
                } else {
                    break;
                }
            }
            std::string tok;
            while (pos < data.size() && !std::isspace(data[pos]) && data[pos] != '#') {
                tok.push_back(static_cast<char>(data[pos++]));
            }
            return tok;
        };
        int w = std::atoi(next_tok().c_str());
        int h = std::atoi(next_tok().c_str());
        int maxv = std::atoi(next_tok().c_str());
        if (pos < data.size() && std::isspace(data[pos])) ++pos;
        if (w <= 0 || h <= 0 || maxv != 255 ||
            pos + static_cast<size_t>(w) * static_cast<size_t>(h) * 3u > data.size()) {
            out_error = "Invalid P6 PPM: " + filepath;
            return false;
        }
        out_tex.id = id;
        out_tex.w = w;
        out_tex.h = h;
        out_tex.pixels.resize(static_cast<size_t>(w) * static_cast<size_t>(h));
        out_tex.source_info = "ppm:" + path_to_utf8(fp.filename());
        for (int i = 0; i < w * h; ++i) {
            uint8_t r = data[pos + i * 3 + 0];
            uint8_t g = data[pos + i * 3 + 1];
            uint8_t b = data[pos + i * 3 + 2];
            out_tex.pixels[static_cast<size_t>(i)] = pack_rgb565(r, g, b);
        }
        return true;
    }

    out_error = "Unsupported texture format (use 24-bit BMP or P6 PPM): " + filepath;
    return false;
}

void generate_procedural_bitmask(const std::string& kind, int& out_w, int& out_h, std::vector<uint8_t>& out_planes) {
    std::string k = to_lower_ascii(kind);

    if (k == "bonsai_foliage_vol") {
        out_w = 32;
        out_h = 32;
        out_planes.assign(static_cast<size_t>(out_w) * static_cast<size_t>(out_h), 0);

        for (int slice = 0; slice < 8; ++slice) {
            float t = static_cast<float>(slice) / 7.0f; // 0 = bottom, 1 = top
            // Tapered fluffy bonsai foliage cloud across 8 volume slices
            float rad = 13.5f * std::sin(0.35f + t * 2.25f);
            float cx = 15.5f + std::sin(t * 3.1f) * 1.4f;
            float cy = 15.5f + std::cos(t * 2.4f) * 1.2f;

            for (int y = 0; y < out_h; ++y) {
                for (int x = 0; x < out_w; ++x) {
                    float dx = static_cast<float>(x) - cx;
                    float dy = static_cast<float>(y) - cy;
                    float angle = std::atan2(dy, dx);
                    float lobe = 1.0f + 0.16f * std::sin(angle * 5.0f + static_cast<float>(slice) * 0.9f) +
                                 0.10f * std::cos(angle * 3.0f - static_cast<float>(slice) * 0.7f);
                    float dist = std::hypot(dx, dy * 1.12f);
                    if (dist <= rad * lobe) {
                        out_planes[static_cast<size_t>(y) * out_w + x] |= static_cast<uint8_t>(1u << slice);
                    }
                }
            }
        }
        return;
    }

    if (k == "lantern_multiview") {
        out_w = 24;
        out_h = 32;
        out_planes.assign(static_cast<size_t>(out_w) * static_cast<size_t>(out_h), 0);

        for (int view = 0; view < 8; ++view) {
            // 8 views across 0..90 deg azimuth
            float ang = (static_cast<float>(view) / 7.0f) * 1.5707963f;
            float win_x = 11.5f + std::sin(ang - 0.7854f) * 3.2f;

            for (int y = 0; y < out_h; ++y) {
                for (int x = 0; x < out_w; ++x) {
                    bool on = false;
                    float fx = static_cast<float>(x);
                    // Finial jewel
                    if (y >= 2 && y <= 4 && std::fabs(fx - 11.5f) <= (y == 3 ? 1.8f : 0.9f)) on = true;
                    // Pagoda roof (flares out as cos+sin perspective shifts)
                    if (y >= 5 && y <= 10) {
                        float rw = 2.0f + (y - 5) * 1.55f + 0.8f * std::sin(ang * 2.0f);
                        if (std::fabs(fx - 11.5f) <= rw) on = true;
                    }
                    // Fire box (with rotating cutout window slit)
                    if (y >= 11 && y <= 18) {
                        float bw = 4.6f + 0.9f * std::sin(ang * 2.0f);
                        if (std::fabs(fx - 11.5f) <= bw) {
                            on = true;
                            if (y >= 13 && y <= 16 && std::fabs(fx - win_x) <= 1.2f) {
                                on = false;
                            }
                        }
                    }
                    // Middle platform
                    if (y >= 19 && y <= 21 && std::fabs(fx - 11.5f) <= 6.2f) on = true;
                    // Pillar
                    if (y >= 22 && y <= 27 && std::fabs(fx - 11.5f) <= 2.3f) on = true;
                    // Base pedestal
                    if (y >= 28 && y <= 30 && std::fabs(fx - 11.5f) <= 5.5f + (y - 28) * 1.0f) on = true;

                    if (on) {
                        out_planes[static_cast<size_t>(y) * out_w + x] |= static_cast<uint8_t>(1u << view);
                    }
                }
            }
        }
        return;
    }

    // Default: petal_anim (24x24, 8 animated frames of drifting blossom petals & sparkles)
    out_w = 24;
    out_h = 24;
    out_planes.assign(static_cast<size_t>(out_w) * static_cast<size_t>(out_h), 0);
    for (int f = 0; f < 8; ++f) {
        float phase = static_cast<float>(f) * (6.2831853f / 8.0f);
        struct Petal { float cx, cy, rx, ry; };
        Petal petals[4] = {
            {6.0f + std::sin(phase) * 2.5f,  6.0f + std::fmod(f * 2.2f, 16.0f), 2.1f, 1.3f},
            {17.0f + std::cos(phase) * 2.0f, 3.0f + std::fmod(f * 2.0f + 7.0f, 18.0f), 1.8f, 1.2f},
            {11.5f + std::sin(phase + 1.4f) * 3.0f, 11.0f + std::cos(phase) * 2.5f, 1.6f, 1.6f},
            {4.0f + std::fmod(f * 2.4f, 16.0f), 19.0f + std::sin(phase) * 1.8f, 1.5f, 1.1f},
        };
        for (int y = 0; y < out_h; ++y) {
            for (int x = 0; x < out_w; ++x) {
                bool on = false;
                for (const auto& pt : petals) {
                    float nx = (static_cast<float>(x) - pt.cx) / pt.rx;
                    float ny = (static_cast<float>(y) - pt.cy) / pt.ry;
                    if (nx * nx + ny * ny <= 1.0f) {
                        on = true;
                        break;
                    }
                }
                if (on) {
                    out_planes[static_cast<size_t>(y) * out_w + x] |= static_cast<uint8_t>(1u << f);
                }
            }
        }
    }
}

bool load_viewer_scene_yaml(const std::string& path, ViewerScene& out_scene, std::string& out_error) {
    try {
        std::filesystem::path yaml_path = utf8_to_path(path);
        std::ifstream ifs(yaml_path, std::ios::binary);
        if (!ifs) {
            out_error = "Cannot open YAML file: " + path;
            return false;
        }
        YAML::Node root = YAML::Load(ifs);
        if (!root || !root.IsMap()) {
            out_error = "YAML root is not a map";
            return false;
        }

        ViewerScene sc;
        sc.title = root["title"].as<std::string>("未命名混合盆景");
        if (root["background"] && root["background"].IsSequence() && root["background"].size() >= 3) {
            sc.bg_r = clamp_u8_int(root["background"][0].as<int>(10));
            sc.bg_g = clamp_u8_int(root["background"][1].as<int>(15));
            sc.bg_b = clamp_u8_int(root["background"][2].as<int>(24));
        }
        sc.world_scale = root["world_scale"].as<float>(1.0f);
        const YAML::Node& const_root = root;
        YAML::Node camera_node = const_root["camera"];
        if (camera_node.IsDefined() && !camera_node.IsNull()) {
            YAML::Node cam = camera_node;
            sc.default_pitch = cam["default_pitch"].as<double>(28.0);
            sc.default_yaw = cam["default_yaw"].as<double>(45.0);
            sc.parallax_max_offset = cam["parallax_max_offset"].as<float>(0.04f);
        }
        sc.postproc_alpha = root["postproc_alpha"].as<float>(1.0f);

        std::filesystem::path yaml_dir = yaml_path.parent_path();

        if (root["textures"] && root["textures"].IsSequence()) {
            for (const auto& tn : root["textures"]) {
                std::string tid = tn["id"].as<std::string>("");
                if (tid.empty()) continue;
                if (tn["file"]) {
                    std::string rel = tn["file"].as<std::string>();
                    std::filesystem::path full_p = yaml_dir.empty() ? utf8_to_path(rel) : (yaml_dir / utf8_to_path(rel));
                    std::string channel = to_lower_ascii(tn["channel"].as<std::string>("color"));
                    bool gray = channel == "alpha" || channel == "height";
                    Texture565 tex;
                    std::string tex_err;
                    if (load_texture_file(tid, path_to_utf8(full_p), tex, tex_err, gray)) {
                        sc.textures.push_back(std::move(tex));
                    } else {
                        // Fallback to checker texture if external file missing
                        Texture565 fb = make_procedural_texture(tid, "checker", 32);
                        fb.source_info = "missing:" + rel;
                        sc.textures.push_back(std::move(fb));
                    }
                } else {
                    std::string kind = tn["kind"].as<std::string>(tn["procedural"].as<std::string>("checker"));
                    int sz = tn["size"].as<int>(32);
                    sc.textures.push_back(make_procedural_texture(tid, kind, sz));
                }
            }
        }
        int auto_id = 1;
        if (root["primitives"] && root["primitives"].IsSequence()) {
            for (const auto& pn : root["primitives"]) {
                ViewerPrimitive p;
                p.id = pn["id"].as<int>(auto_id++);
                p.name = pn["name"].as<std::string>("Primitive " + std::to_string(p.id));
                std::string tstr = to_lower_ascii(pn["type"].as<std::string>("convex_poly"));
                p.visible = pn["visible"].as<bool>(true);
                p.detail_pass = pn["detail_pass"].as<bool>(false);
                p.z_bias = pn["z_bias"].as<float>(0.0f);

                p.render_order = pn["render_order"].as<int>(-1);
                if (tstr == "postproc_layer") {
                    p.type = PrimitiveType::PostProcLayer;
                    p.render_order = pn["render_order"].as<int>(255);
                    p.use_lighting = false;
                    p.postproc_layers = pn["layers"].as<int>(1);
                    p.postproc_spacing = pn["spacing"].as<float>(0.0f);
                    p.postproc_deform_strength = pn["deform_strength"].as<float>(1.0f);
                    const std::string blend = to_lower_ascii(pn["blend"].as<std::string>("screen"));
                    if (blend == "alpha") p.postproc_blend = PostProcBlend::Alpha;
                    else if (blend == "add") p.postproc_blend = PostProcBlend::Add;
                    else if (blend == "multiply") p.postproc_blend = PostProcBlend::Multiply;
                    else p.postproc_blend = PostProcBlend::Screen;
                    p.texture_id = pn["texture"].as<std::string>("");
                    p.alpha_texture_id = pn["alpha_texture"].as<std::string>("");
                    p.height_texture_id = pn["height_texture"].as<std::string>("");
                    p.parallax_strength = pn["parallax_strength"].as<float>(0.0f);
                    p.parallax_max_offset = pn["parallax_max_offset"].as<float>(0.04f);
                    parse_rgba(pn["color"], p.color);
                    if (pn["vertices"] && pn["vertices"].IsSequence()) {
                        for (const auto& vn : pn["vertices"]) {
                            PolyVertex v;
                            parse_scalar_expr(vn, "x", "x_expr", v.x, 0.0f);
                            parse_scalar_expr(vn, "y", "y_expr", v.y, 0.0f);
                            parse_scalar_expr(vn, "z", "z_expr", v.z, 0.0f);
                            v.u = vn["u"].as<float>(0.0f);
                            v.v = vn["v"].as<float>(0.0f);
                            p.vertices.push_back(std::move(v));
                        }
                    }
                } else if (tstr == "volume_pair") {
                    p.type = PrimitiveType::VolumePair;
                    parse_scalar_expr(pn, "x", "x_expr", p.pos_x, 0.0f);
                    parse_scalar_expr(pn, "y", "y_expr", p.pos_y, 0.0f);
                    parse_scalar_expr(pn, "z", "z_expr", p.pos_z, 0.0f);
                    p.volume_pair_w = pn["w"].as<int>(0);
                    p.volume_pair_h = pn["h"].as<int>(0);
                    p.volume_pair_scale = pn["scale"].as<float>(1.0f);
                    p.volume_blend_pitch_min = pn["blend_pitch"][0].as<float>(10.0f);
                    p.volume_blend_pitch_max = pn["blend_pitch"][1].as<float>(60.0f);
                    p.volume_deform_strength = pn["deform_strength"].as<float>(1.0f);
                    if (pn["slices"] && pn["slices"].IsSequence() && pn["slices"].size() >= 2) {
                        for (int side = 0; side < 2; ++side) {
                            YAML::Node sn = pn["slices"][side];
                            decode_hex_bytes(sn["bitplanes_hex"].as<std::string>(""), p.volume_pair_bits[side]);
                            parse_rgba(sn["color"], p.volume_pair_colors[side]);
                            p.volume_pair_steps[side] = sn["step"].as<float>(0.0f);
                            for (int c = 0; c < 3; ++c) {
                                p.volume_pair_origins[side][c] = sn["origin"][c].as<float>(0.0f);
                                p.volume_pair_normals[side][c] = sn["normal"][c].as<float>(0.0f);
                                p.volume_pair_u[side][c] = sn["axis_u"][c].as<float>(0.0f);
                                p.volume_pair_v[side][c] = sn["axis_v"][c].as<float>(0.0f);
                            }
                        }
                    }
                } else if (tstr == "bitmask_1bit" || tstr == "bitmask" || tstr == "1bit") {
                    p.type = PrimitiveType::Bitmask1Bit;
                    parse_scalar_expr(pn, "x", "x_expr", p.pos_x, 0.0f);
                    parse_scalar_expr(pn, "y", "y_expr", p.pos_y, 0.0f);
                    parse_scalar_expr(pn, "z", "z_expr", p.pos_z, 0.0f);

                    std::string mstr = to_lower_ascii(pn["mode"].as<std::string>("anim"));
                    if (mstr == "multiview" || mstr == "multi_view") p.bitmask_mode = BitmaskMode::MultiView;
                    else if (mstr == "volume") p.bitmask_mode = BitmaskMode::Volume;
                    else p.bitmask_mode = BitmaskMode::Anim;

                    p.mask_scale = pn["scale"].as<float>(1.0f);
                    p.anim_fps = pn["fps"].as<float>(8.0f);
                    p.view_axis = pn["view_axis"].as<std::string>("angle_z");
                    p.angle_min = pn["angle_min"].as<float>(0.0f);
                    p.angle_max = pn["angle_max"].as<float>(90.0f);
                    p.dither_interp = pn["dither_interp"].as<bool>(false);

                    if (pn["slice_step"] && pn["slice_step"].IsSequence() && pn["slice_step"].size() >= 3) {
                        p.slice_step_x = pn["slice_step"][0].as<float>(0.0f);
                        p.slice_step_y = pn["slice_step"][1].as<float>(0.0f);
                        p.slice_step_z = pn["slice_step"][2].as<float>(3.0f);
                    }

                    parse_rgba(pn["color"], p.color);
                    if (pn["slice_colors"] && pn["slice_colors"].IsSequence() && pn["slice_colors"].size() >= 8) {
                        p.has_slice_colors = true;
                        for (int k = 0; k < 8; ++k) {
                            parse_rgba(pn["slice_colors"][k], p.slice_colors[k]);
                        }
                    }

                    if (pn["bitplanes_hex"] && pn["w"] && pn["h"]) {
                        p.mask_w = pn["w"].as<int>(0);
                        p.mask_h = pn["h"].as<int>(0);
                        std::vector<uint8_t> bytes;
                        if (decode_hex_bytes(pn["bitplanes_hex"].as<std::string>(""), bytes) &&
                            p.mask_w > 0 && p.mask_h > 0 &&
                            bytes.size() >= static_cast<size_t>(p.mask_w) * static_cast<size_t>(p.mask_h)) {
                            bytes.resize(static_cast<size_t>(p.mask_w) * static_cast<size_t>(p.mask_h));
                            p.bitplanes = std::move(bytes);
                            p.generator_name = "inline_hex";
                        }
                    }
                    if (p.bitplanes.empty()) {
                        std::string gen = pn["generator"].as<std::string>("petal_anim");
                        p.generator_name = gen;
                        generate_procedural_bitmask(gen, p.mask_w, p.mask_h, p.bitplanes);
                    }
                } else if (tstr == "ellipse") {
                    p.type = PrimitiveType::Ellipse;
                    parse_scalar_expr(pn, "x", "x_expr", p.pos_x, 0.0f);
                    parse_scalar_expr(pn, "y", "y_expr", p.pos_y, 0.0f);
                    parse_scalar_expr(pn, "z", "z_expr", p.pos_z, 0.0f);
                    p.rx = pn["rx"].as<float>(24.0f);
                    p.ry = pn["ry"].as<float>(16.0f);
                    if (pn["ellipse_axes"] && pn["ellipse_axes"].IsSequence() && pn["ellipse_axes"].size() >= 3) {
                        p.has_ellipse_axes = true;
                        for (int axis = 0; axis < 3; ++axis) {
                            for (int c = 0; c < 3; ++c) p.ellipse_axes[axis][c] = pn["ellipse_axes"][axis][c].as<float>(0.0f);
                        }
                    }
                    parse_rgba(pn["color"], p.color);
                    p.draw_border = pn["draw_border"].as<bool>(false);
                    parse_rgba(pn["border_color"], p.border_color);
                } else {
                    p.type = PrimitiveType::ConvexPoly;
                    p.backface_cull = pn["backface_cull"].as<bool>(true);
                    p.pixel_cull = pn["pixel_cull"].as<bool>(true);
                    std::string cull_mode = to_lower_ascii(pn["cull"].as<std::string>("default"));
                    if (cull_mode == "none") p.backface_cull = false;
                    else if (cull_mode == "backface") p.backface_cull = true;
                    p.use_lighting = pn["use_lighting"].as<bool>(true);
                    p.alpha_texture_id = pn["alpha_texture"].as<std::string>("");
                    p.height_texture_id = pn["height_texture"].as<std::string>("");
                    p.parallax_strength = pn["parallax_strength"].as<float>(0.0f);
                    parse_rgba(pn["color"], p.color);
                    p.texture_id = pn["texture"].as<std::string>("");
                    p.alpha_texture_id = pn["alpha_texture"].as<std::string>("");
                    p.height_texture_id = pn["height_texture"].as<std::string>("");
                    p.parallax_strength = pn["parallax_strength"].as<float>(0.0f);
                    p.parallax_max_offset = pn["parallax_max_offset"].as<float>(0.04f);
                    if (pn["uv_transform"]) {
                        YAML::Node uv = pn["uv_transform"];
                        p.uv_scale_u = uv["scale_u"].as<float>(1.0f);
                        p.uv_scale_v = uv["scale_v"].as<float>(1.0f);
                        p.uv_offset_u = uv["offset_u"].as<float>(0.0f);
                        p.uv_offset_v = uv["offset_v"].as<float>(0.0f);
                        p.uv_rot_deg = uv["rot"].as<float>(0.0f);
                    }
                    p.draw_border = pn["draw_border"].as<bool>(false);
                    parse_rgba(pn["border_color"], p.border_color);
                    if (pn["normal"] && pn["normal"].IsSequence() && pn["normal"].size() >= 3) {
                        p.has_normal = true;
                        p.nx = pn["normal"][0].as<float>(0.0f);
                        p.ny = pn["normal"][1].as<float>(0.0f);
                        p.nz = pn["normal"][2].as<float>(1.0f);
                    }
                    if (pn["vertices"] && pn["vertices"].IsSequence()) {
                        for (const auto& vn : pn["vertices"]) {
                            PolyVertex v;
                            parse_scalar_expr(vn, "x", "x_expr", v.x, 0.0f);
                            parse_scalar_expr(vn, "y", "y_expr", v.y, 0.0f);
                            parse_scalar_expr(vn, "z", "z_expr", v.z, 0.0f);
                            v.u = vn["u"].as<float>(0.0f);
                            v.v = vn["v"].as<float>(0.0f);
                            p.vertices.push_back(std::move(v));
                        }
                    }
                }

                p.recompile_all();
                sc.primitives.push_back(std::move(p));
            }
        }

        sc.resolve_textures();

        if (root["view_table"] && root["view_table"].IsMap()) {
            YAML::Node vtn = root["view_table"];
            ViewTable vt;
            if (vtn["pitch_range"] && vtn["pitch_range"].IsSequence() && vtn["pitch_range"].size() >= 2) {
                vt.pitch_min = vtn["pitch_range"][0].as<float>(10.0f);
                vt.pitch_max = vtn["pitch_range"][1].as<float>(60.0f);
            }
            if (vtn["yaw_range"] && vtn["yaw_range"].IsSequence() && vtn["yaw_range"].size() >= 2) {
                vt.yaw_min = vtn["yaw_range"][0].as<float>(-15.0f);
                vt.yaw_max = vtn["yaw_range"][1].as<float>(105.0f);
            }
            vt.pitch_cells = vtn["pitch_cells"].as<int>(0);
            vt.yaw_cells = vtn["yaw_cells"].as<int>(0);
            const int n_prims = static_cast<int>(sc.primitives.size());
            if (vtn["cells"] && vtn["cells"].IsSequence()) {
                for (const auto& cn : vtn["cells"]) {
                    ViewTableCell cell;
                    cell.dynamic_sort = cn["dynamic_sort"].as<bool>(false);
                    if (cn["draw"] && cn["draw"].IsSequence()) {
                        for (const auto& dn : cn["draw"]) {
                            int idx = dn.as<int>(-1);
                            if (idx >= 0 && idx < n_prims) cell.draw.push_back(idx);
                        }
                    }
                    if (cn["test"] && cn["test"].IsSequence()) {
                        for (const auto& tn : cn["test"]) {
                            int idx = tn.as<int>(-1);
                            if (idx >= 0 && idx < n_prims) cell.test.push_back(idx);
                        }
                    }
                    vt.cells.push_back(std::move(cell));
                }
            }
            if (vt.pitch_cells > 0 && vt.yaw_cells > 0 &&
                vt.cells.size() == static_cast<size_t>(vt.pitch_cells * vt.yaw_cells)) {
                vt.enabled = true;
                sc.view_table = std::move(vt);
            }
        }

        out_scene = std::move(sc);
        return true;
    } catch (const std::exception& ex) {
        out_error = ex.what();
        return false;
    }
}

ViewerScene make_demo_bonsai_scene() {
    ViewerScene sc;
    sc.title = "微光盆景 (A+B混合演示)";
    sc.bg_r = 11;
    sc.bg_g = 15;
    sc.bg_b = 24;
    sc.world_scale = 1.0f;
    sc.default_pitch = 28.0;
    sc.default_yaw = 45.0;

    sc.textures.push_back(make_procedural_texture("ceramic", "ceramic", 32));
    sc.textures.push_back(make_procedural_texture("soil", "soil", 32));
    sc.textures.push_back(make_procedural_texture("bark", "bark", 32));
    sc.textures.push_back(make_procedural_texture("moss", "moss", 32));

    int next_id = 1;

    // 0. Base drop shadow ellipse underneath pot
    {
        ViewerPrimitive sh;
        sh.id = next_id++;
        sh.name = "底座投影";
        sh.type = PrimitiveType::Ellipse;
        sh.pos_x.set(0.0f);
        sh.pos_y.set(0.0f);
        sh.pos_z.set(-88.0f);
        sh.rx = 74.0f;
        sh.ry = 44.0f;
        sh.color = {6, 9, 15, 210};
        sh.z_bias = -10.0f;
        sc.primitives.push_back(std::move(sh));
    }

    // 1. Tapered ceramic pot (6 convex quad faces, CCW when viewed from outside)
    const float bx = 52.0f, by = 40.0f, bz = -84.0f;
    const float tx = 66.0f, ty = 50.0f, tz = -34.0f;

    const float b0[3] = {-bx, -by, bz};
    const float b1[3] = { bx, -by, bz};
    const float b2[3] = { bx,  by, bz};
    const float b3[3] = {-bx,  by, bz};

    const float t0[3] = {-tx, -ty, tz};
    const float t1[3] = { tx, -ty, tz};
    const float t2[3] = { tx,  ty, tz};
    const float t3[3] = {-tx,  ty, tz};

    add_prism_face(sc, next_id, "花盆-前(-Y)",   b0, b1, t1, t0, {225, 228, 232, 255}, "ceramic", true, true);
    add_prism_face(sc, next_id, "花盆-右(+X)",   b1, b2, t2, t1, {210, 216, 222, 255}, "ceramic", true, true);
    add_prism_face(sc, next_id, "花盆-后(+Y)",   b2, b3, t3, t2, {195, 200, 208, 255}, "ceramic", true, true);
    add_prism_face(sc, next_id, "花盆-左(-X)",   b3, b0, t0, t3, {205, 210, 218, 255}, "ceramic", true, true);
    add_prism_face(sc, next_id, "花盆-底面(-Z)", b3, b2, b1, b0, {140, 145, 152, 255}, "ceramic", false, false);
    add_prism_face(sc, next_id, "花盆-顶缘(+Z)", t0, t1, t2, t3, {236, 240, 244, 255}, "ceramic", true, true);

    // 2. Soil & moss surface inset inside pot rim
    {
        const float sx = 58.0f, sy = 42.0f, sz = -33.2f;
        const float s0[3] = {-sx, -sy, sz};
        const float s1[3] = { sx, -sy, sz};
        const float s2[3] = { sx,  sy, sz};
        const float s3[3] = {-sx,  sy, sz};
        add_prism_face(sc, next_id, "盆土层", s0, s1, s2, s3, {255, 255, 255, 255}, "soil", true, true);
    }
    {
        const float mx0[3] = {-20.0f, -26.0f, -32.6f};
        const float mx1[3] = { 48.0f, -24.0f, -32.6f};
        const float mx2[3] = { 44.0f,  24.0f, -32.6f};
        const float mx3[3] = {-10.0f,  28.0f, -32.6f};
        add_prism_face(sc, next_id, "青苔垫", mx0, mx1, mx2, mx3, {230, 250, 225, 255}, "moss", false, true);
    }

    // 3. Low-poly gnarled trunk segment 1 (base -> mid bend)
    {
        const float kb0[3] = {-10.0f, -10.0f, -33.0f};
        const float kb1[3] = { 10.0f, -10.0f, -33.0f};
        const float kb2[3] = { 10.0f,  10.0f, -33.0f};
        const float kb3[3] = {-10.0f,  10.0f, -33.0f};

        const float km0[3] = {-18.0f, -7.0f, 12.0f};
        const float km1[3] = { -1.0f, -7.0f, 12.0f};
        const float km2[3] = { -1.0f,  8.0f, 12.0f};
        const float km3[3] = {-18.0f,  8.0f, 12.0f};

        add_prism_face(sc, next_id, "主干下段-前", kb0, kb1, km1, km0, {255, 245, 238, 255}, "bark", true, true);
        add_prism_face(sc, next_id, "主干下段-右", kb1, kb2, km2, km1, {245, 235, 228, 255}, "bark", true, true);
        add_prism_face(sc, next_id, "主干下段-后", kb2, kb3, km3, km2, {230, 220, 212, 255}, "bark", true, true);
        add_prism_face(sc, next_id, "主干下段-左", kb3, kb0, km0, km3, {240, 230, 222, 255}, "bark", true, true);

        // Segment 2 (mid bend -> upper canopy)
        const float kt0[3] = {  4.0f, -6.0f, 56.0f};
        const float kt1[3] = { 17.0f, -6.0f, 56.0f};
        const float kt2[3] = { 17.0f,  6.0f, 56.0f};
        const float kt3[3] = {  4.0f,  6.0f, 56.0f};

        add_prism_face(sc, next_id, "主干上段-前", km0, km1, kt1, kt0, {255, 245, 238, 255}, "bark", true, true);
        add_prism_face(sc, next_id, "主干上段-右", km1, km2, kt2, kt1, {245, 235, 228, 255}, "bark", true, true);
        add_prism_face(sc, next_id, "主干上段-后", km2, km3, kt3, kt2, {230, 220, 212, 255}, "bark", true, true);
        add_prism_face(sc, next_id, "主干上段-左", km3, km0, kt0, kt3, {240, 230, 222, 255}, "bark", true, true);
    }

    // 4. 1-Bit MultiView stone lantern (8 silhouettes across angle_z 0..90)
    {
        ViewerPrimitive lantern;
        lantern.id = next_id++;
        lantern.name = "石灯笼 (1bit多视角)";
        lantern.type = PrimitiveType::Bitmask1Bit;
        lantern.bitmask_mode = BitmaskMode::MultiView;
        lantern.generator_name = "lantern_multiview";
        generate_procedural_bitmask("lantern_multiview", lantern.mask_w, lantern.mask_h, lantern.bitplanes);
        lantern.pos_x.set(-34.0f);
        lantern.pos_y.set(16.0f);
        lantern.pos_z.set(-10.0f);
        lantern.mask_scale = 2.0f;
        lantern.view_axis = "angle_z";
        lantern.angle_min = 0.0f;
        lantern.angle_max = 90.0f;
        lantern.dither_interp = true;
        lantern.color = {184, 192, 200, 255};
        lantern.detail_pass = true;
        sc.primitives.push_back(std::move(lantern));
    }

    // 5. 1-Bit Volume Foliage Cloud - side pad (8 stacked slices)
    {
        ViewerPrimitive fol2;
        fol2.id = next_id++;
        fol2.name = "侧枝树冠 (1bit体积)";
        fol2.type = PrimitiveType::Bitmask1Bit;
        fol2.bitmask_mode = BitmaskMode::Volume;
        fol2.generator_name = "bonsai_foliage_vol";
        generate_procedural_bitmask("bonsai_foliage_vol", fol2.mask_w, fol2.mask_h, fol2.bitplanes);
        fol2.pos_x.set(-34.0f, "${base} + sin(${time_s} * 1.4) * 1.8");
        fol2.pos_y.set(-6.0f);
        fol2.pos_z.set(22.0f);
        fol2.mask_scale = 2.2f;
        fol2.slice_step_x = 0.0f;
        fol2.slice_step_y = 0.0f;
        fol2.slice_step_z = 3.2f;
        fol2.has_slice_colors = true;
        fol2.slice_colors = {{
            {34, 86, 48, 255}, {44, 106, 56, 255}, {56, 126, 64, 255}, {68, 146, 72, 255},
            {84, 166, 82, 255}, {102, 184, 92, 255}, {122, 202, 106, 255}, {148, 222, 124, 255}
        }};
        fol2.color = {90, 175, 86, 255};
        fol2.detail_pass = true;
        sc.primitives.push_back(std::move(fol2));
    }

    // 6. 1-Bit Volume Foliage Cloud - main crown
    {
        ViewerPrimitive fol1;
        fol1.id = next_id++;
        fol1.name = "主树冠 (1bit体积)";
        fol1.type = PrimitiveType::Bitmask1Bit;
        fol1.bitmask_mode = BitmaskMode::Volume;
        fol1.generator_name = "bonsai_foliage_vol";
        generate_procedural_bitmask("bonsai_foliage_vol", fol1.mask_w, fol1.mask_h, fol1.bitplanes);
        fol1.pos_x.set(16.0f, "${base} + sin(${time_s} * 1.2 + 0.5) * 2.2 + ${shake} * 4.0 * sin(${time_s} * 18.0)");
        fol1.pos_y.set(2.0f);
        fol1.pos_z.set(58.0f);
        fol1.mask_scale = 3.3f;
        fol1.slice_step_x = 0.0f;
        fol1.slice_step_y = 0.0f;
        fol1.slice_step_z = 4.2f;
        fol1.has_slice_colors = true;
        fol1.slice_colors = {{
            {30, 80, 44, 255}, {40, 100, 52, 255}, {52, 122, 62, 255}, {66, 144, 72, 255},
            {82, 164, 82, 255}, {100, 184, 94, 255}, {120, 204, 108, 255}, {148, 226, 128, 255}
        }};
        fol1.color = {92, 182, 90, 255};
        fol1.detail_pass = true;
        sc.primitives.push_back(std::move(fol1));
    }

    // 7. 1-Bit Anim floating blossom petals (8 frames packed in 1 byte/pixel)
    {
        ViewerPrimitive petals;
        petals.id = next_id++;
        petals.name = "飘落花瓣 (1bit帧动画)";
        petals.type = PrimitiveType::Bitmask1Bit;
        petals.bitmask_mode = BitmaskMode::Anim;
        petals.generator_name = "petal_anim";
        generate_procedural_bitmask("petal_anim", petals.mask_w, petals.mask_h, petals.bitplanes);
        petals.pos_x.set(42.0f, "${base} + sin(${time_s} * 0.9) * 8.0");
        petals.pos_y.set(-16.0f);
        petals.pos_z.set(82.0f, "${base} + cos(${time_s} * 1.1) * 4.0");
        petals.mask_scale = 2.8f;
        petals.anim_fps = 6.5f;
        petals.color = {246, 168, 198, 255};
        petals.detail_pass = true;
        sc.primitives.push_back(std::move(petals));
    }

    for (auto& p : sc.primitives) {
        p.recompile_all();
    }
    sc.resolve_textures();
    build_scene_view_table(sc, 10.0f, 60.0f, 8, -15.0f, 105.0f, 16);
    return sc;
}

void build_scene_view_table(ViewerScene& sc,
                            float pitch_min, float pitch_max, int pitch_cells,
                            float yaw_min, float yaw_max, int yaw_cells) {
    if (pitch_cells <= 0 || yaw_cells <= 0 || pitch_max <= pitch_min || yaw_max <= yaw_min) return;
    ViewTable vt;
    vt.enabled = true;
    vt.pitch_min = pitch_min;
    vt.pitch_max = pitch_max;
    vt.pitch_cells = pitch_cells;
    vt.yaw_min = yaw_min;
    vt.yaw_max = yaw_max;
    vt.yaw_cells = yaw_cells;
    vt.cells.resize(static_cast<size_t>(pitch_cells * yaw_cells));

    constexpr float kDeg2Rad = 3.14159265358979323846f / 180.0f;
    auto view_w = [&](float p_deg, float y_deg) {
        float p = p_deg * kDeg2Rad, y = y_deg * kDeg2Rad;
        float cp = std::cos(p), sp = std::sin(p);
        float cy = std::cos(y), sy = std::sin(y);
        return std::array<float, 3>{sy * cp, -cy * cp, sp};
    };

    auto prim_normal = [](const ViewerPrimitive& pr) -> std::array<float, 3> {
        if (pr.has_normal) {
            float l = std::sqrt(pr.nx * pr.nx + pr.ny * pr.ny + pr.nz * pr.nz);
            if (l > 1e-6f) return {pr.nx / l, pr.ny / l, pr.nz / l};
        }
        if (pr.vertices.size() >= 3) {
            float ax = pr.vertices[1].x.base - pr.vertices[0].x.base;
            float ay = pr.vertices[1].y.base - pr.vertices[0].y.base;
            float az = pr.vertices[1].z.base - pr.vertices[0].z.base;
            float bx = pr.vertices[2].x.base - pr.vertices[0].x.base;
            float by = pr.vertices[2].y.base - pr.vertices[0].y.base;
            float bz = pr.vertices[2].z.base - pr.vertices[0].z.base;
            float nx = ay * bz - az * by;
            float ny = az * bx - ax * bz;
            float nz = ax * by - ay * bx;
            float l = std::sqrt(nx * nx + ny * ny + nz * nz);
            if (l > 1e-6f) return {nx / l, ny / l, nz / l};
        }
        return {0.0f, 0.0f, 1.0f};
    };

    auto prim_depth = [](const ViewerPrimitive& pr, const std::array<float, 3>& w) -> float {
        if (pr.type == PrimitiveType::ConvexPoly && !pr.vertices.empty()) {
            float s = 0.0f;
            for (const auto& v : pr.vertices) {
                s += v.x.base * w[0] + v.y.base * w[1] + v.z.base * w[2];
            }
            return (s / static_cast<float>(pr.vertices.size())) + pr.z_bias;
        }
        float d = pr.pos_x.base * w[0] + pr.pos_y.base * w[1] + pr.pos_z.base * w[2] + pr.z_bias;
        if (pr.type == PrimitiveType::Bitmask1Bit && pr.bitmask_mode == BitmaskMode::Volume) {
            d += 3.5f * (pr.slice_step_x * w[0] + pr.slice_step_y * w[1] + pr.slice_step_z * w[2]);
        }
        return d;
    };

    const float dp = (pitch_max - pitch_min) / static_cast<float>(pitch_cells);
    const float dy = (yaw_max - yaw_min) / static_cast<float>(yaw_cells);
    const float eps = 0.015f;

    for (int ip = 0; ip < pitch_cells; ++ip) {
        float cp0 = pitch_min + ip * dp, cp1 = cp0 + dp, cp_mid = 0.5f * (cp0 + cp1);
        for (int iy = 0; iy < yaw_cells; ++iy) {
            float cy0 = yaw_min + iy * dy, cy1 = cy0 + dy, cy_mid = 0.5f * (cy0 + cy1);
            std::array<std::array<float, 3>, 9> ws{};
            int si = 0;
            for (float sp : {cp0, cp_mid, cp1}) {
                for (float sy : {cy0, cy_mid, cy1}) {
                    ws[si++] = view_w(sp, sy);
                }
            }
            auto wc = view_w(cp_mid, cy_mid);
            std::array<std::array<float, 3>, 4> w_corners = {
                view_w(cp0, cy0), view_w(cp0, cy1), view_w(cp1, cy0), view_w(cp1, cy1)
            };

            ViewTableCell cell;
            bool has_dyn = false;
            for (int idx = 0; idx < static_cast<int>(sc.primitives.size()); ++idx) {
                const auto& pr = sc.primitives[static_cast<size_t>(idx)];
                bool prim_dyn = !pr.pos_x.expr.empty() || !pr.pos_y.expr.empty() || !pr.pos_z.expr.empty();
                for (const auto& v : pr.vertices) {
                    if (!v.x.expr.empty() || !v.y.expr.empty() || !v.z.expr.empty()) prim_dyn = true;
                }
                if (pr.type != PrimitiveType::ConvexPoly || !pr.backface_cull) {
                    cell.draw.push_back(idx);
                    if (prim_dyn) has_dyn = true;
                    continue;
                }
                auto n = prim_normal(pr);
                float d_min = 1e9f, d_max = -1e9f;
                for (const auto& w : ws) {
                    float d = n[0] * w[0] + n[1] * w[1] + n[2] * w[2];
                    d_min = std::min(d_min, d);
                    d_max = std::max(d_max, d);
                }
                if (d_max <= -eps) continue;
                cell.draw.push_back(idx);
                if (prim_dyn) has_dyn = true;
                if (d_min <= eps) cell.test.push_back(idx);
            }

            std::stable_sort(cell.draw.begin(), cell.draw.end(), [&](int a, int b) {
                return prim_depth(sc.primitives[a], wc) < prim_depth(sc.primitives[b], wc);
            });

            cell.dynamic_sort = has_dyn;
            if (!cell.dynamic_sort && cell.draw.size() > 1) {
                for (const auto& corner_w : w_corners) {
                    for (size_t k = 0; k + 1 < cell.draw.size(); ++k) {
                        float da = prim_depth(sc.primitives[cell.draw[k]], corner_w);
                        float db = prim_depth(sc.primitives[cell.draw[k + 1]], corner_w);
                        if (da > db + 0.5f) {
                            cell.dynamic_sort = true;
                            break;
                        }
                    }
                    if (cell.dynamic_sort) break;
                }
            }
            vt.cells[static_cast<size_t>(ip * yaw_cells + iy)] = std::move(cell);
        }
    }
    sc.view_table = std::move(vt);
}

} // namespace pollux
