#include "expr_eval.hpp"
#include "ui_kit.hpp"
#include "viewer_imu.hpp"
#include "viewer_io.hpp"
#include "viewer_renderer.hpp"
#include "viewer_scene.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

extern "C" {
    __declspec(dllexport) unsigned long NvOptimusEnablement = 0x00000001;
    __declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}

namespace pollux {
namespace {

constexpr float kPiF = 3.14159265358979323846f;
constexpr float kDeg2RadF = kPiF / 180.0f;

std::string fmt1(double v) {
    char b[48];
    std::snprintf(b, sizeof(b), "%.1f", v);
    return b;
}

std::string fmt2(double v) {
    char b[48];
    std::snprintf(b, sizeof(b), "%.2f", v);
    return b;
}

std::filesystem::path utf8_to_path(const std::string& utf8_str) {
    return std::filesystem::path(
        std::u8string(reinterpret_cast<const char8_t*>(utf8_str.data()), utf8_str.size()));
}

std::string path_to_utf8(const std::filesystem::path& p) {
    std::u8string u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::filesystem::path get_executable_dir() {
#ifdef _WIN32
    wchar_t buf[MAX_PATH * 4]{};
    DWORD len = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (len > 0 && len < std::size(buf)) {
        return std::filesystem::path(buf).parent_path();
    }
#endif
    if (const char* base = SDL_GetBasePath()) {
        return utf8_to_path(base);
    }
    std::error_code ec;
    return std::filesystem::current_path(ec);
}

bool dir_has_yaml_files(const std::filesystem::path& dir) {
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec)) return false;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        std::string ext = entry.path().extension().string();
        for (char& c : ext) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        }
        if (ext == ".yaml" || ext == ".yml") return true;
    }
    return false;
}

std::filesystem::path discover_scenes_dir() {
    std::error_code ec;
    std::filesystem::path cwd = std::filesystem::current_path(ec);
    std::filesystem::path exe_dir = get_executable_dir();
    std::vector<std::filesystem::path> candidates = {
        cwd / "scenes",
        cwd.parent_path() / "scenes",
        exe_dir.parent_path() / "scenes",
        exe_dir / "scenes",
        cwd / "tools" / "bonsai_viewer" / "scenes",
    };
    for (const auto& cand : candidates) {
        if (dir_has_yaml_files(cand)) return std::filesystem::weakly_canonical(cand, ec);
    }
    for (const auto& cand : candidates) {
        if (std::filesystem::is_directory(cand, ec)) return std::filesystem::weakly_canonical(cand, ec);
    }
    return exe_dir.parent_path() / "scenes";
}

struct ViewerAppState {
    ViewerScene scene;
    ViewerImu imu;
    ViewerRenderer renderer;
    ExprVars vars;

    PipelineMode pipeline_mode = PipelineMode::Hybrid_116_Plus_Detail;
    DebugOverlay debug_overlay = DebugOverlay::None;
    bool use_fixed_point = true;
    bool use_view_table = true;
    bool paused = false;
    bool running = true;

    int selected_idx = 0;
    double elapsed_ms = 0.0;
    float fps = 60.0f;
    float dpi_scale = 1.0f;
    float user_zoom = 1.0f;

    float left_scroll = 0.0f;
    float inspector_scroll = 0.0f;

    bool dragging_gizmo = false;
    bool dragging_gizmo_yaw = false;

    // YAML scene loader & hot reload
    std::filesystem::path scenes_dir;
    std::string yaml_name = "demo_hybrid_bonsai.yaml";
    std::string loaded_yaml_path;
    bool using_builtin_fallback = false;
    bool hot_reload = true;
    uint64_t last_hot_check_ms = 0;
    bool has_file_mtime = false;
    std::filesystem::file_time_type last_file_mtime{};

    bool show_yaml_dropdown = false;
    bool yaml_dropdown_opened_this_frame = false;
    std::vector<std::string> yaml_files;
    RectF yaml_dropdown_rect{0, 0, 240, 180};

    std::string toast_msg;
    uint64_t toast_until_ms = 0;

    bool cursor_on_canvas = false;
    float canvas_cursor_x = 233.0f;
    float canvas_cursor_y = 233.0f;

    void notify(const std::string& msg) {
        toast_msg = msg;
        toast_until_ms = SDL_GetTicks() + 3000;
    }

    void init_scenes_dir() {
        scenes_dir = discover_scenes_dir();
    }

    std::string resolve_yaml_path() const {
        std::string clean = yaml_name;
        while (!clean.empty() && clean.front() == ' ') clean.erase(clean.begin());
        while (!clean.empty() && clean.back() == ' ') clean.pop_back();
        if (clean.empty()) clean = "demo_hybrid_bonsai.yaml";
        std::filesystem::path base_dir = scenes_dir.empty() ? std::filesystem::path("scenes") : scenes_dir;
        if (clean.find('/') == std::string::npos && clean.find('\\') == std::string::npos) {
            return path_to_utf8(base_dir / utf8_to_path(clean));
        }
        std::error_code ec;
        std::filesystem::path p = utf8_to_path(clean);
        if (std::filesystem::exists(p, ec)) return clean;
        return path_to_utf8(base_dir / p.filename());
    }

    void refresh_yaml_list() {
        yaml_files.clear();
        std::filesystem::path dir = scenes_dir.empty() ? std::filesystem::path("scenes") : scenes_dir;
        std::error_code ec;
        if (!std::filesystem::is_directory(dir, ec)) return;
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            std::string ext = entry.path().extension().string();
            for (char& c : ext) {
                if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            }
            if (ext == ".yaml" || ext == ".yml") {
                yaml_files.push_back(path_to_utf8(entry.path().filename()));
            }
        }
        std::sort(yaml_files.begin(), yaml_files.end());
    }

    bool load_scene_file(const std::string& path, bool reset_cam) {
        ViewerScene loaded;
        std::string err;
        if (!load_viewer_scene_yaml(path, loaded, err)) {
            notify("加载失败: " + err);
            return false;
        }
        scene = std::move(loaded);
        loaded_yaml_path = path;
        using_builtin_fallback = false;
        if (selected_idx >= static_cast<int>(scene.primitives.size())) {
            selected_idx = scene.primitives.empty() ? -1 : 0;
        }
        if (reset_cam) {
            imu.reset(scene.default_pitch, scene.default_yaw);
        }
        std::error_code ec;
        std::filesystem::path fp = utf8_to_path(path);
        auto mt = std::filesystem::last_write_time(fp, ec);
        if (!ec) {
            last_file_mtime = mt;
            has_file_mtime = true;
        } else {
            has_file_mtime = false;
        }
        notify("已加载: " + path_to_utf8(fp.filename()));
        return true;
    }

    void check_hot_reload(uint64_t now_ms) {
        if (!hot_reload || using_builtin_fallback || loaded_yaml_path.empty()) return;
        if (now_ms - last_hot_check_ms < 300) return;
        last_hot_check_ms = now_ms;

        std::error_code ec;
        auto mt = std::filesystem::last_write_time(utf8_to_path(loaded_yaml_path), ec);
        if (ec) return;
        if (!has_file_mtime || mt != last_file_mtime) {
            last_file_mtime = mt;
            has_file_mtime = true;
            load_scene_file(loaded_yaml_path, false);
        }
    }
};

void draw_3d_imu_gizmo(UiKit& ui, RectF box, ViewerImu& imu, bool& dragging, bool& dragging_yaw) {
    ui.fill_rect(box, {16, 20, 27, 255});
    ui.stroke_rect(box, dragging ? Color{86, 172, 255, 255} : Color{50, 58, 72, 255});
    ui.push_clip(box);

    const float cx = box.x + box.w * 0.5f;
    const float cy = box.y + box.h * 0.5f + 6.0f;
    const float scale = std::min(box.w, box.h) * 0.34f;
    const float fov = 3.6f;

    auto project = [&](const Vec3& local_p, float& sx, float& sy, float& depth) {
        Vec3 r = imu.rotate_vec(local_p);
        float persp = fov / std::max(0.8f, fov - static_cast<float>(r.z));
        sx = cx + static_cast<float>(r.x) * scale * persp;
        sy = cy - static_cast<float>(r.y) * scale * persp;
        depth = static_cast<float>(r.z);
    };

    ui.draw_circle_outline(cx, cy, scale * 1.16f, 48, {44, 54, 68, 180});

    constexpr int kSeg = 36;
    const double z_front = 0.22;
    const double z_back = -0.22;
    struct Pt2 { float x, y, z; };
    Pt2 front_ring[kSeg], back_ring[kSeg];
    for (int i = 0; i < kSeg; ++i) {
        double a = (2.0 * 3.14159265358979323846 * i) / kSeg;
        double lx = std::cos(a), ly = std::sin(a);
        project({lx, ly, z_front}, front_ring[i].x, front_ring[i].y, front_ring[i].z);
        project({lx, ly, z_back},  back_ring[i].x,  back_ring[i].y,  back_ring[i].z);
    }

    Vec3 front_norm = imu.rotate_vec({0, 0, 1});
    bool front_visible = front_norm.z >= 0.0;

    for (int i = 0; i < kSeg; ++i) {
        int j = (i + 1) % kSeg;
        ui.draw_line(back_ring[i].x, back_ring[i].y, back_ring[j].x, back_ring[j].y, {75, 86, 102, 220});
    }
    for (int i = 0; i < kSeg; i += 3) {
        ui.draw_line(back_ring[i].x, back_ring[i].y, front_ring[i].x, front_ring[i].y, {95, 108, 128, 175});
    }
    Color front_col = front_visible ? Color{140, 195, 255, 255} : Color{95, 105, 125, 190};
    for (int i = 0; i < kSeg; ++i) {
        int j = (i + 1) % kSeg;
        ui.draw_line(front_ring[i].x, front_ring[i].y, front_ring[j].x, front_ring[j].y, front_col);
    }

    Pt2 oled_ring[kSeg];
    for (int i = 0; i < kSeg; ++i) {
        double a = (2.0 * 3.14159265358979323846 * i) / kSeg;
        project({std::cos(a) * 0.78, std::sin(a) * 0.78, z_front + 0.01}, oled_ring[i].x, oled_ring[i].y, oled_ring[i].z);
    }
    for (int i = 0; i < kSeg; ++i) {
        int j = (i + 1) % kSeg;
        ui.draw_line(oled_ring[i].x, oled_ring[i].y, oled_ring[j].x, oled_ring[j].y,
                     front_visible ? Color{224, 98, 76, 230} : Color{80, 60, 60, 140});
    }

    float tx, ty, tz;
    project({0.0, 0.62, z_front + 0.02}, tx, ty, tz);
    ui.fill_circle(tx, ty, 4.0f, 12, {235, 96, 78, 255});

    float ox, oy, oz;
    project({0, 0, 0}, ox, oy, oz);
    struct Axis { Vec3 dir; Color col; const char* lbl; };
    Axis axes[3] = {
        {{1.36, 0, 0}, {240, 88, 88, 255}, "X"},
        {{0, 1.36, 0}, {88, 214, 130, 255}, "Y"},
        {{0, 0, 1.32}, {88, 174, 255, 255}, "Z"},
    };
    for (const auto& ax : axes) {
        float ex, ey, ez;
        project(ax.dir, ex, ey, ez);
        ui.draw_line(ox, oy, ex, ey, ax.col);
        ui.fill_circle(ex, ey, 3.0f, 10, ax.col);
        ui.draw_text(ex + 4.0f, ey - 7.0f, ax.lbl, ax.col, true, true);
    }

    // Gravity vector
    float gx, gy, gz;
    project({imu.ax * 0.9, -imu.ay * 0.9, -imu.az * 0.9}, gx, gy, gz);
    ui.draw_line(ox, oy, gx, gy, {250, 210, 75, 210});
    ui.fill_circle(gx, gy, 3.0f, 10, {250, 210, 75, 255});

    ui.draw_text(box.x + 6, box.y + 4, "左键: 重力X/Y | 右键: 陀螺仪Z", {132, 148, 170, 235}, true, false);
    if (imu.shake > 0.05) {
        ui.draw_text(box.x + 6, box.y + box.h - 17, "SHAKE: " + fmt2(imu.shake), {250, 175, 72, 255}, true, true);
    }
    ui.pop_clip();

    bool hover = box.contains(ui.input.mouse_x, ui.input.mouse_y);
    if (hover && ui.input.left_pressed) {
        dragging = true;
        dragging_yaw = ui.input.shift_down;
        imu.auto_sway = false;
    }
    if (hover && ui.input.right_pressed) {
        dragging = true;
        dragging_yaw = true;
        imu.auto_sway = false;
    }
    if (!ui.input.left_down && !ui.input.right_down) {
        dragging = false;
    }
    if (dragging) {
        imu.apply_drag(ui.input.mouse_dx, ui.input.mouse_dy, dragging_yaw);
    }
    if (hover && std::fabs(ui.input.wheel_y) > 0.01f) {
        imu.encoder += ui.input.wheel_y * 12.0;
    }
}

void draw_top_bar(UiKit& ui, RectF bar, ViewerAppState& app) {
    ui.fill_rect(bar, {22, 27, 36, 255});
    ui.draw_line(bar.x, bar.y + bar.h, bar.x + bar.w, bar.y + bar.h, {46, 54, 68, 255});

    float x = bar.x + 12.0f;
    const float y = bar.y + 8.0f;
    const float bh = 28.0f;

    ui.draw_text(x, y + 3.0f, "Pollux 混合查看器", {230, 238, 250, 255}, false, false);
    x += 145.0f;

    // YAML scene input + dropdown + reload + hot reload
    RectF yaml_box{x, y, 180.0f, bh};
    ui.text_input("yaml_path", yaml_box, app.yaml_name, "scene.yaml", true, false, false);
    x += 184.0f;

    if (ui.button({x, y, 56.0f, bh}, "列表▾", app.show_yaml_dropdown, {74, 158, 255, 255}, true)) {
        app.show_yaml_dropdown = !app.show_yaml_dropdown;
        if (app.show_yaml_dropdown) {
            app.yaml_dropdown_opened_this_frame = true;
            app.refresh_yaml_list();
        }
    }
    app.yaml_dropdown_rect = {yaml_box.x, yaml_box.y + bh + 2.0f, 240.0f, 200.0f};
    x += 60.0f;

    if (ui.button({x, y, 70.0f, bh}, "重载(F5)", false, {88, 196, 130, 255}, true)) {
        app.load_scene_file(app.resolve_yaml_path(), false);
    }
    x += 74.0f;

    ui.toggle_chip({x, y, 68.0f, bh}, "热重载", app.hot_reload, {88, 196, 130, 255});
    x += 76.0f;

    // Pipeline mode chips
    const PipelineMode modes[3] = {
        PipelineMode::Hybrid_116_Plus_Detail,
        PipelineMode::FastFill_116_Only,
        PipelineMode::Full_466_Native
    };
    const float mw[3] = {102.0f, 76.0f, 68.0f};
    for (int i = 0; i < 3; ++i) {
        bool active = (app.pipeline_mode == modes[i]);
        if (ui.button({x, y, mw[i], bh}, pipeline_mode_label(modes[i]), active, {74, 158, 255, 255}, true)) {
            app.pipeline_mode = modes[i];
        }
        x += mw[i] + 4.0f;
    }

    x += 4.0f;
    ui.toggle_chip({x, y, 74.0f, bh}, "定点 Q14", app.use_fixed_point, {236, 156, 66, 255});
    x += 78.0f;

    ui.toggle_chip({x, y, 74.0f, bh}, "查表剔除", app.use_view_table, {88, 196, 130, 255});
    x += 78.0f;

    ui.toggle_chip({x, y, 66.0f, bh}, app.paused ? "已暂停" : "运行中", app.paused, {235, 106, 86, 255});

    // Right aligned FPS / render ms
    char stats_str[64];
    std::snprintf(stats_str, sizeof(stats_str), "%.0f FPS | %.2f ms",
                  app.fps, app.renderer.stats().render_ms);
    int tw = ui.measure_text(stats_str, true, true);
    ui.draw_text(bar.x + bar.w - tw - 12.0f, y + 6.0f, stats_str, {158, 180, 206, 255}, true, true);
}

void draw_yaml_dropdown_popup(UiKit& ui, ViewerAppState& app) {
    RectF r = app.yaml_dropdown_rect;
    float item_h = 26.0f;
    float total_h = std::clamp(static_cast<float>(std::max<size_t>(1, app.yaml_files.size())) * item_h + 12.0f, 44.0f, 240.0f);
    r.h = total_h;
    app.yaml_dropdown_rect = r;

    ui.fill_rect({r.x + 3, r.y + 4, r.w, r.h}, {4, 6, 10, 170});
    ui.fill_rect(r, {24, 30, 40, 250});
    ui.stroke_rect(r, {86, 172, 255, 255});

    if (app.yaml_files.empty()) {
        ui.draw_text(r.x + 10, r.y + 12, "scenes/ 目录暂无 .yaml 文件", {145, 160, 180, 255}, true, false);
        return;
    }

    ui.push_clip(r);
    float iy = r.y + 6.0f;
    for (const auto& fn : app.yaml_files) {
        RectF ir{r.x + 6.0f, iy, r.w - 12.0f, item_h - 2.0f};
        bool cur = (fn == app.yaml_name);
        if (ui.button(ir, fn, cur, {74, 158, 255, 255}, true)) {
            app.yaml_name = fn;
            app.load_scene_file(app.resolve_yaml_path(), true);
            app.show_yaml_dropdown = false;
        }
        iy += item_h;
    }
    ui.pop_clip();
}

void draw_left_sidebar(UiKit& ui, RectF panel, ViewerAppState& app) {
    ui.fill_rect(panel, {20, 24, 32, 255});
    ui.draw_line(panel.x + panel.w, panel.y, panel.x + panel.w, panel.y + panel.h, {44, 52, 66, 255});

    RectF hdr{panel.x, panel.y, panel.w, 32.0f};
    ui.fill_rect(hdr, {26, 31, 41, 255});
    ui.draw_line(hdr.x, hdr.y + hdr.h, hdr.x + hdr.w, hdr.y + hdr.h, {44, 52, 66, 255});
    ui.draw_text(hdr.x + 12, hdr.y + 8, "IMU 姿态与调试视图", {228, 236, 248, 255}, false, false);

    RectF content{panel.x, panel.y + 32.0f, panel.w, panel.h - 32.0f};
    if (content.contains(ui.input.mouse_x, ui.input.mouse_y) && std::fabs(ui.input.wheel_y) > 0.01f && !app.dragging_gizmo) {
        app.left_scroll -= ui.input.wheel_y * 32.0f;
    }

    ui.push_clip(content);
    float x = content.x + 10.0f;
    float w = content.w - 20.0f;
    float y = content.y + 10.0f - app.left_scroll;

    // 3D IMU Gizmo
    RectF gizmo_box{x, y, w, 195.0f};
    draw_3d_imu_gizmo(ui, gizmo_box, app.imu, app.dragging_gizmo, app.dragging_gizmo_yaw);
    y += 203.0f;

    // IMU control buttons row 1
    float bw = (w - 6.0f) * 0.5f;
    if (ui.button({x, y, bw, 26.0f}, "归零 (45°)", false, {74, 158, 255, 255}, true)) {
        app.imu.reset(app.scene.default_pitch, app.scene.default_yaw);
    }
    if (ui.button({x + bw + 6.0f, y, bw, 26.0f}, "摇晃脉冲", false, {240, 146, 66, 255}, true)) {
        app.imu.trigger_shake(1.2);
    }
    y += 32.0f;

    // IMU toggles row 2
    ui.toggle_chip({x, y, bw, 26.0f}, "自动摆动", app.imu.auto_sway, {88, 196, 130, 255});
    ui.toggle_chip({x + bw + 6.0f, y, bw, 26.0f}, "Yaw回正", app.imu.yaw_auto_center, {74, 158, 255, 255});
    y += 32.0f;

    ui.toggle_chip({x, y, w, 24.0f}, "重力倾斜回弹 (Spring Return)", app.imu.spring_return, {164, 134, 245, 255});
    y += 32.0f;

    // Debug Overlay selector
    ui.draw_text(x, y, "渲染调试视图:", {160, 176, 198, 255}, true, false);
    y += 20.0f;
    const DebugOverlay overlays[5] = {
        DebugOverlay::None,
        DebugOverlay::WireframeBounds,
        DebugOverlay::DetailPassMask,
        DebugOverlay::OverdrawHeatmap,
        DebugOverlay::UvChecker
    };
    float chip_w = (w - 6.0f) * 0.5f;
    for (int i = 0; i < 5; ++i) {
        float cx = x + (i % 2) * (chip_w + 6.0f);
        float cy = y + (i / 2) * 28.0f;
        float cw = (i == 4) ? w : chip_w;
        bool active = (app.debug_overlay == overlays[i]);
        if (ui.button({cx, cy, cw, 24.0f}, debug_overlay_label(overlays[i]), active, {86, 172, 255, 255}, true)) {
            app.debug_overlay = overlays[i];
        }
    }
    y += 92.0f;

    // Live IMU / Camera Readout Table
    ui.draw_text(x, y, "相机与传感器实时状态:", {160, 176, 198, 255}, true, false);
    y += 20.0f;
    auto readouts = app.imu.list_readouts(app.elapsed_ms);
    for (const auto& rd : readouts) {
        RectF row{x, y, w, 20.0f};
        ui.fill_rect(row, {26, 31, 40, 220});
        ui.draw_text(x + 6, y + 2, rd.label, {158, 174, 196, 255}, true, false);
        std::string val_s = fmt1(rd.value) + (rd.unit[0] ? std::string(" ") + rd.unit : "");
        int vw = ui.measure_text(val_s, true, true);
        ui.draw_text(x + w - vw - 6, y + 2, val_s, {220, 232, 248, 255}, true, true);
        y += 22.0f;
    }

    float max_scroll = std::max(0.0f, (y + app.left_scroll + 16.0f) - (content.y + content.h));
    app.left_scroll = std::clamp(app.left_scroll, 0.0f, max_scroll);
    ui.pop_clip();
}

void draw_device_workspace(UiKit& ui,
                           SDL_Renderer* sdl_renderer,
                           SDL_Texture* screen_tex,
                           RectF area,
                           ViewerAppState& app) {
    ui.fill_rect(area, {14, 17, 23, 255});

    SDL_SetRenderDrawColor(sdl_renderer, 34, 41, 52, 255);
    for (float y = area.y + 20; y < area.y + area.h - 36; y += 28.0f) {
        for (float x = area.x + 20; x < area.x + area.w - 20; x += 28.0f) {
            SDL_RenderPoint(sdl_renderer, x, y);
        }
    }

    float avail_w = area.w - 76.0f;
    float avail_h = area.h - 106.0f;
    float screen_d = std::clamp(std::min(avail_w, avail_h), 240.0f, 520.0f);
    if (avail_w >= 466.0f && avail_h >= 466.0f) {
        screen_d = 466.0f;
    }

    float cx = area.x + area.w * 0.5f;
    float cy = area.y + (area.h - 34.0f) * 0.5f;
    float screen_r = screen_d * 0.5f;

    ui.fill_circle(cx + 10.0f, cy + 16.0f, screen_r + 29.0f, 72, {4, 6, 10, 170});
    ui.fill_rect({cx - screen_r - 33.0f, cy - 68.0f, 10.0f, 34.0f}, {62, 70, 84, 255});
    ui.stroke_rect({cx - screen_r - 33.0f, cy - 68.0f, 10.0f, 34.0f}, {98, 110, 128, 255});
    ui.fill_rect({cx - screen_r - 33.0f, cy + 34.0f, 10.0f, 34.0f}, {204, 82, 66, 255});
    ui.stroke_rect({cx - screen_r - 33.0f, cy + 34.0f, 10.0f, 34.0f}, {236, 116, 98, 255});

    ui.fill_rect({cx - 18.0f, cy + screen_r + 22.0f, 36.0f, 8.0f}, {48, 54, 66, 255});
    ui.stroke_rect({cx - 18.0f, cy + screen_r + 22.0f, 36.0f, 8.0f}, {86, 96, 114, 255});

    ui.fill_circle(cx, cy, screen_r + 26.0f, 80, {32, 36, 44, 255});
    ui.draw_circle_outline(cx, cy, screen_r + 26.0f, 80, {88, 98, 115, 255});

    const int kTicks = 48;
    float enc_rad = static_cast<float>(app.imu.encoder) * kDeg2RadF;
    for (int i = 0; i < kTicks; ++i) {
        float a = enc_rad + (2.0f * kPiF * i) / kTicks;
        float r0 = screen_r + 17.0f;
        float r1 = screen_r + ((i % 4 == 0) ? 24.0f : 21.0f);
        Color tc = (i == 0) ? Color{234, 96, 76, 255}
                            : ((i % 4 == 0) ? Color{112, 128, 152, 210} : Color{64, 72, 86, 180});
        ui.draw_line(cx + std::cos(a) * r0, cy + std::sin(a) * r0,
                     cx + std::cos(a) * r1, cy + std::sin(a) * r1, tc);
    }

    ui.fill_circle(cx, cy, screen_r + 12.0f, 80, {10, 11, 14, 255});
    ui.draw_circle_outline(cx, cy, screen_r + 12.0f, 80, {56, 62, 74, 255});

    SDL_UpdateTexture(screen_tex, nullptr, app.renderer.argb8888_data(),
                      ViewerRenderer::kFullSize * static_cast<int>(sizeof(uint32_t)));
    SDL_FRect dst{cx - screen_r, cy - screen_r, screen_d, screen_d};
    SDL_RenderTexture(sdl_renderer, screen_tex, nullptr, &dst);

    ui.draw_circle_outline(cx, cy, screen_r + 0.5f, 80, {255, 255, 255, 42});

    // Canvas picking & encoder wheel
    float dx = ui.input.mouse_x - cx;
    float dy = ui.input.mouse_y - cy;
    app.cursor_on_canvas = (std::hypot(dx, dy) <= screen_r);
    float canvas_scale = static_cast<float>(ViewerRenderer::kFullSize) / screen_d;
    float cpx = (ui.input.mouse_x - dst.x) * canvas_scale;
    float cpy = (ui.input.mouse_y - dst.y) * canvas_scale;

    if (app.cursor_on_canvas) {
        app.canvas_cursor_x = cpx;
        app.canvas_cursor_y = cpy;
        if (std::fabs(ui.input.wheel_y) > 0.01f) {
            app.imu.encoder += ui.input.wheel_y * 10.0;
        }
        if (ui.input.left_pressed) {
            int hit = app.renderer.hit_test(app.scene, cpx, cpy);
            if (hit >= 0) app.selected_idx = hit;
        }
    }

    // Telemetry bottom bar
    const auto& st = app.renderer.stats();
    RectF bar{area.x, area.y + area.h - 32.0f, area.w, 32.0f};
    ui.fill_rect(bar, {20, 24, 32, 255});
    ui.draw_line(bar.x, bar.y, bar.x + bar.w, bar.y, {44, 52, 66, 255});

    char info[256];
    const char* tbl_tag = st.used_view_table ? (st.used_precomputed_order ? "查表+预排序" : "查表+动态排") : "运行时剔除";
    std::snprintf(info, sizeof(info),
                  "P1:%d | P2:%d(%.1f%%) | Overdraw:%.2f/%d | 剔除:%d/%d | %s(格#%d, 点乘:%d)",
                  st.phase1_pixels, st.phase2_detail_pixels, st.detail_screen_pct,
                  st.avg_overdraw, st.max_overdraw, st.culled_primitives, st.total_primitives,
                  tbl_tag, st.active_view_cell, st.runtime_dot_tests);
    ui.draw_text_clipped({bar.x + 10, bar.y, bar.w - 20, bar.h}, info, {168, 186, 210, 255}, true, true);
}

void draw_inspector(UiKit& ui, RectF panel, ViewerAppState& app) {
    ui.fill_rect(panel, {20, 24, 32, 255});
    ui.draw_line(panel.x, panel.y, panel.x, panel.y + panel.h, {44, 52, 66, 255});

    RectF hdr{panel.x, panel.y, panel.w, 32.0f};
    ui.fill_rect(hdr, {26, 31, 41, 255});
    ui.draw_line(hdr.x, hdr.y + hdr.h, hdr.x + hdr.w, hdr.y + hdr.h, {44, 52, 66, 255});
    ui.draw_text(hdr.x + 12, hdr.y + 8, "图元与资源检查器 (只读)", {228, 236, 248, 255}, false, false);

    RectF content{panel.x, panel.y + 32.0f, panel.w, panel.h - 32.0f};
    if (content.contains(ui.input.mouse_x, ui.input.mouse_y) && std::fabs(ui.input.wheel_y) > 0.01f) {
        app.inspector_scroll -= ui.input.wheel_y * 34.0f;
    }

    ui.push_clip(content);
    float x = content.x + 10.0f;
    float w = content.w - 20.0f;
    float y = content.y + 10.0f - app.inspector_scroll;

    // Scene info card
    ui.fill_rect({x, y, w, 46.0f}, {26, 32, 42, 255});
    ui.stroke_rect({x, y, w, 46.0f}, {46, 56, 72, 255});
    ui.draw_text_clipped({x + 8, y + 4, w - 16, 20}, "场景: " + app.scene.title, {232, 240, 252, 255}, false, false);
    char meta[128];
    std::snprintf(meta, sizeof(meta), "图元: %zu | 纹理: %zu | 比例: %.2f | %s",
                  app.scene.primitives.size(), app.scene.textures.size(),
                  app.scene.world_scale, app.using_builtin_fallback ? "内置示例" : app.yaml_name.c_str());
    ui.draw_text_clipped({x + 8, y + 25, w - 16, 18}, meta, {148, 166, 190, 255}, true, true);
    y += 54.0f;

    // Primitive list
    ui.draw_text(x, y, "图元列表 (点击查看详情 / 右侧开关显隐):", {158, 174, 196, 255}, true, false);
    y += 20.0f;

    for (int i = 0; i < static_cast<int>(app.scene.primitives.size()); ++i) {
        auto& p = app.scene.primitives[static_cast<size_t>(i)];
        bool is_sel = (i == app.selected_idx);
        RectF row{x, y, w, 24.0f};
        ui.fill_rect(row, is_sel ? Color{42, 68, 102, 255} : Color{25, 30, 39, 255});
        ui.stroke_rect(row, is_sel ? Color{86, 172, 255, 255} : Color{40, 48, 60, 255});

        // Visibility chip
        RectF vis_btn{x + w - 42.0f, y + 2.0f, 38.0f, 20.0f};
        if (ui.button(vis_btn, p.visible ? "显" : "隐", p.visible, {74, 158, 255, 255}, true)) {
            p.visible = !p.visible;
        }

        // Type tag badge
        Color tag_col = (p.type == PrimitiveType::ConvexPoly)
            ? Color{74, 158, 255, 255}
            : ((p.type == PrimitiveType::Bitmask1Bit) ? Color{88, 196, 130, 255} : Color{236, 156, 66, 255});
        ui.fill_rect({x + 4, y + 4, 40.0f, 16.0f}, {tag_col.r, tag_col.g, tag_col.b, 45});
        ui.draw_text(x + 7, y + 4, primitive_type_tag(p.type), tag_col, true, true);

        std::string label = p.name;
        if (p.runtime_culled && p.visible) label += " [剔除]";
        ui.draw_text_clipped({x + 48, y + 3, w - 94, 18}, label,
                             p.runtime_culled ? Color{125, 136, 152, 255} : Color{226, 234, 246, 255},
                             true, false);

        if (ui.input.left_pressed && row.contains(ui.input.mouse_x, ui.input.mouse_y) &&
            !vis_btn.contains(ui.input.mouse_x, ui.input.mouse_y)) {
            app.selected_idx = i;
        }
        y += 26.0f;
    }

    y += 8.0f;

    // Selected primitive read-only detail card
    if (app.selected_idx >= 0 && app.selected_idx < static_cast<int>(app.scene.primitives.size())) {
        const auto& p = app.scene.primitives[static_cast<size_t>(app.selected_idx)];
        ui.draw_text(x, y, "选中图元只读参数:", {230, 238, 250, 255}, false, false);
        y += 22.0f;

        std::vector<std::pair<std::string, std::string>> kv;
        kv.emplace_back("名称", p.name);
        kv.emplace_back("类型", primitive_type_tag(p.type));
        const char* status_str = !p.visible ? "已隐藏"
            : (p.runtime_table_culled ? "查表剔除"
            : (p.runtime_culled ? (p.runtime_dot_tested ? "边界点乘剔除" : "背面剔除")
            : (p.runtime_dot_tested ? "边界点乘绘制" : "查表直绘")));
        kv.emplace_back("状态", status_str);
        kv.emplace_back("深度 (W)", fmt2(p.runtime_depth));
        kv.emplace_back("屏幕包围盒",
                        (p.runtime_bbox_x1 >= p.runtime_bbox_x0)
                            ? ("[" + std::to_string(p.runtime_bbox_x0) + "," + std::to_string(p.runtime_bbox_y0) +
                               "]..[" + std::to_string(p.runtime_bbox_x1) + "," + std::to_string(p.runtime_bbox_y1) + "]")
                            : "无");
        kv.emplace_back("Phase2 细节补全", p.detail_pass ? "启用" : "关闭");

        if (p.type == PrimitiveType::ConvexPoly) {
            kv.emplace_back("顶点数", std::to_string(p.vertices.size()));
            kv.emplace_back("纹理 ID", p.texture_id.empty() ? "(纯色)" : p.texture_id);
            kv.emplace_back("UV 缩放", fmt2(p.uv_scale_u) + " x " + fmt2(p.uv_scale_v));
            kv.emplace_back("UV 偏移/旋转", fmt2(p.uv_offset_u) + "," + fmt2(p.uv_offset_v) + " / " + fmt1(p.uv_rot_deg) + "°");
            kv.emplace_back("背面剔除 / 描边", std::string(p.backface_cull ? "开" : "关") + " / " + (p.draw_border ? "开" : "关"));
        } else if (p.type == PrimitiveType::Bitmask1Bit) {
            kv.emplace_back("1-Bit 模式", bitmask_mode_label(p.bitmask_mode));
            kv.emplace_back("掩码尺寸", std::to_string(p.mask_w) + "x" + std::to_string(p.mask_h) +
                            " (" + std::to_string(p.bitplanes.size()) + "B / 8层)");
            kv.emplace_back("当前激活位", "bit " + std::to_string(p.runtime_active_bit));
            kv.emplace_back("数据源", p.generator_name.empty() ? "bitplanes" : p.generator_name);
            if (p.bitmask_mode == BitmaskMode::MultiView) {
                kv.emplace_back("视角轴范围", p.view_axis + " [" + fmt1(p.angle_min) + ".." + fmt1(p.angle_max) + "]");
            } else if (p.bitmask_mode == BitmaskMode::Volume) {
                kv.emplace_back("切片步长", fmt1(p.slice_step_x) + "," + fmt1(p.slice_step_y) + "," + fmt1(p.slice_step_z));
            } else {
                kv.emplace_back("帧率", fmt1(p.anim_fps) + " fps");
            }
        } else {
            kv.emplace_back("半径 (rx, ry)", fmt1(p.rx) + " x " + fmt1(p.ry));
            kv.emplace_back("描边", p.draw_border ? "开" : "关");
        }

        for (const auto& item : kv) {
            ui.fill_rect({x, y, w, 20.0f}, {26, 32, 42, 235});
            ui.draw_text(x + 6, y + 2, item.first, {150, 166, 188, 255}, true, false);
            int vw = ui.measure_text(item.second, true, true);
            ui.draw_text_clipped({x + 115, y + 2, std::max(40.0f, w - 122.0f), 18.0f},
                                 item.second, {226, 236, 248, 255}, true, true, vw < (w - 125));
            y += 21.0f;
        }
    }

    y += 10.0f;
    ui.draw_text(x, y, "已加载纹理资源:", {158, 174, 196, 255}, true, false);
    y += 20.0f;
    for (const auto& t : app.scene.textures) {
        ui.fill_rect({x, y, w, 20.0f}, {24, 29, 38, 235});
        std::string line = t.id + " (" + std::to_string(t.w) + "x" + std::to_string(t.h) + ") - " + t.source_info;
        ui.draw_text_clipped({x + 6, y + 2, w - 12, 18}, line, {178, 194, 214, 255}, true, true);
        y += 22.0f;
    }

    float max_scroll = std::max(0.0f, (y + app.inspector_scroll + 16.0f) - (content.y + content.h));
    app.inspector_scroll = std::clamp(app.inspector_scroll, 0.0f, max_scroll);
    ui.pop_clip();
}

int run_self_test() {
    std::filesystem::create_directories("build");
    std::ofstream log("build/self_test_log.txt", std::ios::trunc);
    auto log_line = [&](const std::string& s) {
        if (log) log << s << "\n";
        std::printf("%s\n", s.c_str());
    };

    ViewerScene sc;
    std::string err;
    std::filesystem::path demo_path = discover_scenes_dir() / "demo_hybrid_bonsai.yaml";
    if (!load_viewer_scene_yaml(path_to_utf8(demo_path), sc, err)) {
        log_line("[FAIL] Cannot load " + path_to_utf8(demo_path) + ": " + err);
        return 1;
    }
    log_line("[OK] Loaded demo_hybrid_bonsai.yaml: primitives=" + std::to_string(sc.primitives.size()) +
             ", textures=" + std::to_string(sc.textures.size()));

    // 1. Float vs Q14 fixed-point projection accuracy check (< 1.0 px)
    ViewerImu imu;
    imu.reset(sc.default_pitch, sc.default_yaw);
    imu.step(1.0 / 60.0, 0.0);
    auto check_proj_pair = [&](double pitch, double yaw_delta) -> bool {
        ViewerImu ti;
        ti.reset(pitch, 45.0);
        ti.yaw_auto_center = false;
        ti.apply_drag(yaw_delta / 0.65, 0.0, true);
        ti.step(1.0 / 60.0, 100.0);
        OrthoBasis b = ti.compute_ortho_basis();
        const float pts[4][3] = {{-66, -50, -34}, {66, 50, -34}, {17, -6, 56}, {-34, 16, -10}};
        for (const auto& pt : pts) {
            float fx, fy, fd;
            b.project_float(pt[0], pt[1], pt[2], 1.0f, 233.0f, 233.0f, fx, fy, fd);
            int32_t sx_q16 = 0, sy_q16 = 0, dq14 = 0;
            b.project_fixed_q14(static_cast<int32_t>(std::lround(pt[0] * 256.0f)),
                                static_cast<int32_t>(std::lround(pt[1] * 256.0f)),
                                static_cast<int32_t>(std::lround(pt[2] * 256.0f)),
                                256, 233 << 16, 233 << 16, sx_q16, sy_q16, dq14);
            float qx = static_cast<float>(sx_q16) / 65536.0f;
            float qy = static_cast<float>(sy_q16) / 65536.0f;
            if (std::fabs(fx - qx) > 1.0f || std::fabs(fy - qy) > 1.0f) {
                log_line("[FAIL] Float vs Q14 mismatch: float=(" + fmt2(fx) + "," + fmt2(fy) +
                         ") q14=(" + fmt2(qx) + "," + fmt2(qy) + ")");
                return false;
            }
        }
        return true;
    };
    if (!check_proj_pair(28.0, 0.0) || !check_proj_pair(12.0, -30.0) || !check_proj_pair(55.0, 25.0)) {
        return 1;
    }
    log_line("[OK] Float vs Q14 fixed-point projection error < 1.0 px across multiple orientations");

    // 2. Render all 3 pipeline modes
    ExprVars vars;
    imu.fill_vars(vars, 0.0);
    sc.evaluate_all(vars);
    ViewerRenderer ren;

    ren.render(sc, imu, 0.0, PipelineMode::Hybrid_116_Plus_Detail, DebugOverlay::None, true, 0);
    const RenderStats st_hybrid = ren.stats();
    if (st_hybrid.culled_primitives < 1) {
        log_line("[FAIL] Expected >= 1 culled face at default view, got " + std::to_string(st_hybrid.culled_primitives));
        return 1;
    }
    if (st_hybrid.phase1_pixels <= 0 || st_hybrid.phase2_detail_pixels <= 0 || st_hybrid.detail_screen_pct >= 40.0f) {
        log_line("[FAIL] Invalid Hybrid pixel counts: phase1=" + std::to_string(st_hybrid.phase1_pixels) +
                 " phase2=" + std::to_string(st_hybrid.phase2_detail_pixels) +
                 " pct=" + fmt2(st_hybrid.detail_screen_pct) + "%");
        return 1;
    }
    log_line("[OK] Hybrid 116+Detail: phase1=" + std::to_string(st_hybrid.phase1_pixels) +
             "px, phase2=" + std::to_string(st_hybrid.phase2_detail_pixels) + "px (" +
             fmt2(st_hybrid.detail_screen_pct) + "%), culled=" + std::to_string(st_hybrid.culled_primitives) +
             ", avg_overdraw=" + fmt2(st_hybrid.avg_overdraw));

    ren.render(sc, imu, 0.0, PipelineMode::FastFill_116_Only, DebugOverlay::None, true, -1);
    if (ren.stats().phase1_pixels <= 0 || ren.stats().phase2_detail_pixels != 0) {
        log_line("[FAIL] FastFill_116_Only unexpected stats");
        return 1;
    }
    ren.render(sc, imu, 0.0, PipelineMode::Full_466_Native, DebugOverlay::None, false, -1);
    if (ren.stats().phase1_pixels <= 0) {
        log_line("[FAIL] Full_466_Native drew 0 pixels");
        return 1;
    }
    log_line("[OK] All 3 pipeline modes rendered cleanly");

    // 3. Verify 1-bit Anim changes with time and MultiView changes with angle_z
    int anim_idx = -1;
    int mv_idx = -1;
    for (int i = 0; i < static_cast<int>(sc.primitives.size()); ++i) {
        if (sc.primitives[i].type == PrimitiveType::Bitmask1Bit) {
            if (sc.primitives[i].bitmask_mode == BitmaskMode::Anim) anim_idx = i;
            if (sc.primitives[i].bitmask_mode == BitmaskMode::MultiView) mv_idx = i;
        }
    }
    if (anim_idx < 0 || mv_idx < 0) {
        log_line("[FAIL] Missing Anim or MultiView bitmask primitive in demo scene");
        return 1;
    }

    ren.render(sc, imu, 0.0, PipelineMode::Hybrid_116_Plus_Detail, DebugOverlay::None, true, -1);
    int anim_bit_0 = sc.primitives[anim_idx].runtime_active_bit;
    ren.render(sc, imu, 250.0, PipelineMode::Hybrid_116_Plus_Detail, DebugOverlay::None, true, -1);
    int anim_bit_1 = sc.primitives[anim_idx].runtime_active_bit;
    if (anim_bit_0 == anim_bit_1) {
        log_line("[FAIL] Anim active bit did not change across time");
        return 1;
    }

    imu.yaw_auto_center = false;
    imu.reset(28.0, 5.0);
    imu.step(1.0 / 60.0, 0.0);
    ren.render(sc, imu, 0.0, PipelineMode::Hybrid_116_Plus_Detail, DebugOverlay::None, true, -1);
    int mv_bit_low = sc.primitives[mv_idx].runtime_active_bit;

    imu.reset(28.0, 85.0);
    imu.step(1.0 / 60.0, 0.0);
    ren.render(sc, imu, 0.0, PipelineMode::Hybrid_116_Plus_Detail, DebugOverlay::None, true, -1);
    int mv_bit_high = sc.primitives[mv_idx].runtime_active_bit;
    if (mv_bit_low == mv_bit_high) {
        log_line("[FAIL] MultiView active bit did not change across yaw");
        return 1;
    }

    ViewerScene layer_scene;
    layer_scene.world_scale = 2.0f;
    ViewerPrimitive volume;
    volume.id = 1;
    volume.name = "VolumePair SelfTest";
    volume.type = PrimitiveType::VolumePair;
    volume.visible = true;
    volume.pos_x.set(0.0f); volume.pos_y.set(0.0f); volume.pos_z.set(0.0f);
    volume.volume_pair_w = 4; volume.volume_pair_h = 4; volume.volume_pair_scale = 20.0f;
    volume.volume_blend_pitch_min = 0.0f; volume.volume_blend_pitch_max = 70.0f;
    volume.volume_pair_bits[0] = {0x01, 0x01, 0x00, 0x00, 0x01, 0x01, 0x00, 0x00,
                                  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    volume.volume_pair_bits[1] = {0x00, 0x01, 0x01, 0x00, 0x00, 0x01, 0x01, 0x00,
                                  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    volume.volume_pair_colors = {Rgba8{255, 20, 20, 180}, Rgba8{20, 20, 255, 180}};
    volume.volume_pair_origins = {std::array<float,3>{0,0,0}, std::array<float,3>{0,0,0}};
    volume.volume_pair_normals = {std::array<float,3>{0,0,1}, std::array<float,3>{0,1,0}};
    volume.volume_pair_u = {std::array<float,3>{1,0,0}, std::array<float,3>{1,0,0}};
    volume.volume_pair_v = {std::array<float,3>{0,1,0}, std::array<float,3>{0,0,1}};
    volume.volume_pair_steps = {8.0f, 8.0f};
    layer_scene.primitives.push_back(volume);

    ViewerPrimitive post;
    post.id = 2; post.name = "PostProc SelfTest"; post.type = PrimitiveType::PostProcLayer;
    post.render_order = 255; post.postproc_layers = 2; post.postproc_spacing = 4.0f;
    post.color = {80, 120, 255, 160}; post.use_lighting = false;
    for (const auto& v : std::array<std::array<float,5>,4>{{{{-32,-30,-16,0,0}},{{20,-30,-16,1,0}},{{28,-30,24,1,1}},{{-12,-30,12,0,1}}}}) {
        PolyVertex pv; pv.x.set(v[0]); pv.y.set(v[1]); pv.z.set(v[2]); pv.u=v[3]; pv.v=v[4]; post.vertices.push_back(pv);
    }
    layer_scene.primitives.push_back(post);

    ViewerImu layer_imu; layer_imu.yaw_auto_center = false; layer_imu.reset(0.0, 45.0);
    ViewerRenderer layer_renderer;
    int covered_pixels[3] = {};
    std::array<std::vector<uint16_t>, 3> layer_frames;
    const double pitches[3] = {0.0, 35.0, 70.0};
    for (int i = 0; i < 3; ++i) {
        layer_imu.reset(pitches[i], 45.0);
        layer_renderer.render(layer_scene, layer_imu, 0.0, PipelineMode::Hybrid_116_Plus_Detail, DebugOverlay::None, false, -1, false);
        if (layer_renderer.stats().phase1_pixels <= 0 || layer_renderer.stats().phase2_detail_pixels != 0) {
            log_line("[FAIL] New layer native fallback did not render.");
            return 1;
        }
        covered_pixels[i] = layer_renderer.stats().phase1_pixels;
        const uint16_t* framebuffer = layer_renderer.rgb565_466();
        layer_frames[static_cast<size_t>(i)].assign(framebuffer, framebuffer +
            ViewerRenderer::kFullSize * ViewerRenderer::kFullSize);
    }
    auto frame_diff = [&](size_t a, size_t b) {
        int diff = 0;
        for (size_t i = 0; i < layer_frames[a].size(); ++i) {
            if (layer_frames[a][i] != layer_frames[b][i]) ++diff;
        }
        return diff;
    };
    if (covered_pixels[0] == covered_pixels[1] && covered_pixels[1] == covered_pixels[2] &&
        frame_diff(0, 1) == 0 && frame_diff(1, 2) == 0) {
        log_line("[FAIL] Volume pair pitch blending did not affect rendered pixels.");
        return 1;
    }
    ViewerScene post_only_scene = layer_scene;
    post_only_scene.primitives.erase(post_only_scene.primitives.begin());
    ViewerRenderer post_only_renderer;
    post_only_renderer.render(post_only_scene, layer_imu, 0.0, PipelineMode::Full_466_Native,
                              DebugOverlay::None, false, -1, false);
    std::vector<uint16_t> post_frame(post_only_renderer.rgb565_466(), post_only_renderer.rgb565_466() +
        ViewerRenderer::kFullSize * ViewerRenderer::kFullSize);
    ViewerScene blank_scene = post_only_scene;
    blank_scene.primitives.clear();
    ViewerRenderer blank_renderer;
    blank_renderer.render(blank_scene, layer_imu, 0.0, PipelineMode::Full_466_Native,
                          DebugOverlay::None, false, -1, false);
    int post_diff = 0;
    for (size_t i = 0; i < post_frame.size(); ++i) {
        if (post_frame[i] != blank_renderer.rgb565_466()[i]) ++post_diff;
    }
    if (post_diff <= 0) {
        log_line("[FAIL] PostProcLayer did not alter covered framebuffer pixels.");
        return 1;
    }
    const PostProcBlend blend_modes[] = {PostProcBlend::Screen, PostProcBlend::Alpha,
                                          PostProcBlend::Add, PostProcBlend::Multiply};
    std::array<std::vector<uint16_t>, 4> blend_frames;
    for (size_t mode = 0; mode < std::size(blend_modes); ++mode) {
        ViewerScene blend_scene = post_only_scene;
        blend_scene.primitives[0].postproc_blend = blend_modes[mode];
        ViewerRenderer blend_renderer;
        blend_renderer.render(blend_scene, layer_imu, 0.0, PipelineMode::Full_466_Native,
                              DebugOverlay::None, false, -1, false);
        const uint16_t* pixels = blend_renderer.rgb565_466();
        blend_frames[mode].assign(pixels, pixels + ViewerRenderer::kFullSize * ViewerRenderer::kFullSize);
    }
    int distinct_blends = 0;
    for (size_t i = 1; i < blend_frames.size(); ++i) {
        if (std::equal(blend_frames[0].begin(), blend_frames[0].end(), blend_frames[i].begin()) == false) ++distinct_blends;
    }
    if (distinct_blends < 3) {
        log_line("[FAIL] PostProc blend modes do not produce distinct compositing results.");
        return 1;
    }

    ViewerImu deform_imu;
    deform_imu.yaw_auto_center = false;
    deform_imu.reset(60.0, 45.0);
    post_only_scene.primitives[0].postproc_deform_strength = 0.0f;
    post_only_renderer.render(post_only_scene, deform_imu, 0.0, PipelineMode::Full_466_Native,
                              DebugOverlay::None, false, -1, false);
    std::vector<uint16_t> screen_aligned_frame(post_only_renderer.rgb565_466(), post_only_renderer.rgb565_466() +
        ViewerRenderer::kFullSize * ViewerRenderer::kFullSize);
    post_only_scene.primitives[0].postproc_deform_strength = 1.0f;
    post_only_renderer.render(post_only_scene, deform_imu, 0.0, PipelineMode::Full_466_Native,
                              DebugOverlay::None, false, -1, false);
    int deform_diff = 0;
    for (size_t i = 0; i < screen_aligned_frame.size(); ++i) {
        if (screen_aligned_frame[i] != post_only_renderer.rgb565_466()[i]) ++deform_diff;
    }
    if (deform_diff <= 0) {
        log_line("[FAIL] PostProcLayer IMU deformation strength did not alter the framebuffer.");
        return 1;
    }
    log_line("[OK] VolumePair pitch blend and PostProc blend modes/IMU deformation affect rendered pixels");

    log_line("[PASS] All self-test checks succeeded.");
    return 0;
}

int run_check_scene(const std::string& path) {
    std::filesystem::create_directories("build");
    std::ofstream log("build/check_scene_log.txt", std::ios::trunc);
    auto log_line = [&](const std::string& s) {
        if (log) log << s << "\n";
        std::printf("%s\n", s.c_str());
    };

    ViewerScene sc;
    std::string err;
    if (!load_viewer_scene_yaml(path, sc, err)) {
        log_line("[FAIL] Cannot load scene '" + path + "': " + err);
        return 1;
    }

    int cnt_poly = 0, cnt_bitmask = 0, cnt_ellipse = 0, cnt_volume_pair = 0, cnt_postproc = 0;
    for (const auto& p : sc.primitives) {
        if (p.type == PrimitiveType::ConvexPoly) ++cnt_poly;
        else if (p.type == PrimitiveType::Bitmask1Bit) ++cnt_bitmask;
        else if (p.type == PrimitiveType::Ellipse) ++cnt_ellipse;
        else if (p.type == PrimitiveType::VolumePair) ++cnt_volume_pair;
        else if (p.type == PrimitiveType::PostProcLayer) ++cnt_postproc;
    }

    int missing_textures = 0;
    for (const auto& t : sc.textures) {
        if (t.source_info.rfind("missing:", 0) == 0) {
            ++missing_textures;
            log_line("[FAIL] Missing texture '" + t.id + "' (" + t.source_info + ")");
        }
    }

    ViewerImu imu;
    imu.yaw_auto_center = false;
    imu.reset(sc.default_pitch, sc.default_yaw);
    imu.step(1.0 / 60.0, 0.0);

    ExprVars vars;
    imu.fill_vars(vars, 0.0);
    sc.evaluate_all(vars);

    ViewerRenderer ren;
    ren.render(sc, imu, 0.0, PipelineMode::Hybrid_116_Plus_Detail, DebugOverlay::None, true, -1, true);
    const RenderStats st_def = ren.stats();

    auto compare_table_vs_runtime = [&](double pitch, double yaw, const char* tag) -> bool {
        ViewerImu ti;
        ti.yaw_auto_center = false;
        ti.reset(pitch, yaw);
        ti.step(1.0 / 60.0, 0.0);
        ExprVars tv;
        ti.fill_vars(tv, 0.0);
        sc.evaluate_all(tv);

        ren.render(sc, ti, 0.0, PipelineMode::Hybrid_116_Plus_Detail, DebugOverlay::None, true, -1, true);
        RenderStats st_tbl = ren.stats();
        std::vector<uint16_t> fb_tbl(ren.rgb565_466(), ren.rgb565_466() + ViewerRenderer::kFullSize * ViewerRenderer::kFullSize);

        ren.render(sc, ti, 0.0, PipelineMode::Hybrid_116_Plus_Detail, DebugOverlay::None, true, -1, false);
        RenderStats st_rt = ren.stats();
        const uint16_t* fb_rt = ren.rgb565_466();

        int diff_px = 0;
        for (size_t i = 0; i < fb_tbl.size(); ++i) {
            if (fb_tbl[i] != fb_rt[i]) ++diff_px;
        }
        log_line(std::string("[INFO] ") + tag + " (pitch=" + fmt1(pitch) + ", yaw=" + fmt1(yaw) +
                 "): cell=#" + std::to_string(st_tbl.active_view_cell) +
                 ", dot_tests(table=" + std::to_string(st_tbl.runtime_dot_tests) +
                 " vs rt=" + std::to_string(st_rt.runtime_dot_tests) + ")" +
                 ", pre_sort=" + (st_tbl.used_precomputed_order ? "true" : "false") +
                 ", diff_px=" + std::to_string(diff_px));
        if (diff_px > 0) {
            log_line(std::string("[FAIL] Pixel mismatch between view_table and runtime at ") + tag);
            return false;
        }
        if (sc.view_table.valid() && st_tbl.used_view_table && st_tbl.runtime_dot_tests >= st_rt.runtime_dot_tests) {
            log_line(std::string("[FAIL] Expected view_table to reduce runtime dot tests at ") + tag);
            return false;
        }
        return true;
    };

    if (sc.view_table.valid()) {
        log_line("[INFO] ViewTable: " + std::to_string(sc.view_table.pitch_cells) + "x" +
                 std::to_string(sc.view_table.yaw_cells) + " (" + std::to_string(sc.view_table.cells.size()) + " cells), " +
                 "pitch=[" + fmt1(sc.view_table.pitch_min) + ".." + fmt1(sc.view_table.pitch_max) + "], " +
                 "yaw=[" + fmt1(sc.view_table.yaw_min) + ".." + fmt1(sc.view_table.yaw_max) + "]");
    } else {
        log_line("[INFO] ViewTable: none");
    }

    log_line("[INFO] Scene: " + sc.title + " (" + path + ")");
    log_line("[INFO] Primitives: total=" + std::to_string(sc.primitives.size()) +
             " (convex_poly=" + std::to_string(cnt_poly) +
             ", bitmask_1bit=" + std::to_string(cnt_bitmask) +
             ", ellipse=" + std::to_string(cnt_ellipse) +
             ", volume_pair=" + std::to_string(cnt_volume_pair) +
             ", postproc_layer=" + std::to_string(cnt_postproc) + ")");
    log_line("[INFO] Textures: total=" + std::to_string(sc.textures.size()) +
             ", missing=" + std::to_string(missing_textures));

    bool cmp_ok = compare_table_vs_runtime(sc.default_pitch, sc.default_yaw, "Default") &&
                  compare_table_vs_runtime(sc.default_pitch, sc.default_yaw - 25.0, "Yaw-25") &&
                  compare_table_vs_runtime(sc.default_pitch, sc.default_yaw + 25.0, "Yaw+25");

    const bool has_new_layers = cnt_volume_pair > 0 || cnt_postproc > 0;
    if (has_new_layers && (st_def.phase1_pixels <= 0 || st_def.phase2_detail_pixels != 0)) {
        log_line("[FAIL] New volume/post-process layers did not use the native composite path.");
        return 1;
    }

    if (missing_textures > 0 || st_def.phase1_pixels <= 0 || !cmp_ok) {
        log_line("[FAIL] Scene check failed.");
        return 1;
    }
    log_line("[PASS] Scene check succeeded.");
    return 0;
}

} // namespace
} // namespace pollux

int main(int argc, char** argv) {
    using namespace pollux;

    bool self_test = false;
    std::string check_scene_path;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--self-test") {
            self_test = true;
        } else if (arg == "--check-scene" && i + 1 < argc) {
            check_scene_path = argv[++i];
        }
    }

    if (self_test || !check_scene_path.empty()) {
#ifdef _WIN32
        if (GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) == FILE_TYPE_UNKNOWN) {
            if (AttachConsole(ATTACH_PARENT_PROCESS)) {
                FILE* fp = nullptr;
                freopen_s(&fp, "CONOUT$", "w", stdout);
                freopen_s(&fp, "CONOUT$", "w", stderr);
            }
        }
#endif
        if (self_test) return run_self_test();
        return run_check_scene(check_scene_path);
    }

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    float init_scale = 1.0f;
    int init_w = 1440;
    int init_h = 880;
    if (SDL_DisplayID primary_disp = SDL_GetPrimaryDisplay()) {
        float ds = SDL_GetDisplayContentScale(primary_disp);
        if (ds > 0.1f) init_scale = ds;
        SDL_Rect usable{};
        if (SDL_GetDisplayUsableBounds(primary_disp, &usable) && usable.w > 0 && usable.h > 0) {
            init_w = std::min(static_cast<int>(std::lround(1440.0f * init_scale)),
                              static_cast<int>(std::lround(usable.w * 0.94f)));
            init_h = std::min(static_cast<int>(std::lround(880.0f * init_scale)),
                              static_cast<int>(std::lround(usable.h * 0.92f)));
        }
    }

    SDL_Window* window = SDL_CreateWindow(
        "Pollux 混合渲染查看器 (ConvexPoly + UV + 1-Bit Mask + 116²/466²)",
        init_w, init_h,
        SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window) {
        std::fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }

    SDL_Renderer* sdl_renderer = SDL_CreateRenderer(window, "direct3d12,direct3d11,vulkan,opengl");
    if (!sdl_renderer) {
        sdl_renderer = SDL_CreateRenderer(window, nullptr);
    }
    if (!sdl_renderer) {
        std::fprintf(stderr, "SDL_CreateRenderer failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 1;
    }
    SDL_SetRenderVSync(sdl_renderer, 1);

    SDL_Texture* screen_tex = SDL_CreateTexture(
        sdl_renderer,
        SDL_PIXELFORMAT_ARGB8888,
        SDL_TEXTUREACCESS_STREAMING,
        ViewerRenderer::kFullSize,
        ViewerRenderer::kFullSize);
    SDL_SetTextureBlendMode(screen_tex, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(screen_tex, SDL_SCALEMODE_LINEAR);

    float win_scale = SDL_GetWindowDisplayScale(window);
    if (win_scale <= 0.1f) win_scale = init_scale;
    SDL_SetRenderScale(sdl_renderer, win_scale, win_scale);

    UiKit ui;
    ui.init(window, sdl_renderer, win_scale);

    ViewerAppState app;
    app.dpi_scale = win_scale;
    app.init_scenes_dir();
    app.refresh_yaml_list();
    if (!app.load_scene_file(app.resolve_yaml_path(), true)) {
        if (!app.yaml_files.empty()) {
            app.yaml_name = app.yaml_files.front();
        }
        if (app.yaml_files.empty() || !app.load_scene_file(app.resolve_yaml_path(), true)) {
            app.scene = make_demo_bonsai_scene();
            app.using_builtin_fallback = true;
            app.imu.reset(app.scene.default_pitch, app.scene.default_yaw);
            app.notify("未找到 YAML，已加载内置混合演示场景");
        }
    }

    uint64_t last_ticks = SDL_GetTicks();

    while (app.running) {
        float display_scale = SDL_GetWindowDisplayScale(window);
        if (display_scale <= 0.1f) display_scale = 1.0f;
        float effective_scale = std::clamp(display_scale * app.user_zoom, 0.75f, 3.0f);
        app.dpi_scale = effective_scale;
        SDL_SetRenderScale(sdl_renderer, effective_scale, effective_scale);
        ui.set_dpi_scale(effective_scale);

        ui.input.begin_frame();
        app.yaml_dropdown_opened_this_frame = false;

        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_EVENT_MOUSE_MOTION ||
                ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
                ev.type == SDL_EVENT_MOUSE_BUTTON_UP ||
                ev.type == SDL_EVENT_MOUSE_WHEEL) {
                SDL_ConvertEventToRenderCoordinates(sdl_renderer, &ev);
            }
            switch (ev.type) {
                case SDL_EVENT_QUIT:
                    app.running = false;
                    break;
                case SDL_EVENT_MOUSE_MOTION:
                    ui.input.mouse_x = ev.motion.x;
                    ui.input.mouse_y = ev.motion.y;
                    ui.input.mouse_dx += ev.motion.xrel;
                    ui.input.mouse_dy += ev.motion.yrel;
                    break;
                case SDL_EVENT_MOUSE_BUTTON_DOWN:
                    ui.input.mouse_x = ev.button.x;
                    ui.input.mouse_y = ev.button.y;
                    if (ev.button.button == SDL_BUTTON_LEFT) {
                        ui.input.left_down = true;
                        ui.input.left_pressed = true;
                    } else if (ev.button.button == SDL_BUTTON_RIGHT) {
                        ui.input.right_down = true;
                        ui.input.right_pressed = true;
                    }
                    break;
                case SDL_EVENT_MOUSE_BUTTON_UP:
                    ui.input.mouse_x = ev.button.x;
                    ui.input.mouse_y = ev.button.y;
                    if (ev.button.button == SDL_BUTTON_LEFT) {
                        ui.input.left_down = false;
                        ui.input.left_released = true;
                    } else if (ev.button.button == SDL_BUTTON_RIGHT) {
                        ui.input.right_down = false;
                        ui.input.right_released = true;
                    }
                    break;
                case SDL_EVENT_MOUSE_WHEEL:
                    ui.input.wheel_y += ev.wheel.y;
                    break;
                case SDL_EVENT_TEXT_INPUT:
                    if (ev.text.text) ui.input.text_entered += ev.text.text;
                    break;
                case SDL_EVENT_KEY_DOWN: {
                    ui.input.keys_pressed.push_back(ev.key.key);
                    SDL_Keymod mod = ev.key.mod;
                    ui.input.shift_down = (mod & SDL_KMOD_SHIFT) != 0;
                    ui.input.ctrl_down = (mod & SDL_KMOD_CTRL) != 0;
                    if (!ui.has_focus()) {
                        if (ev.key.key == SDLK_SPACE) {
                            app.paused = !app.paused;
                        } else if (ev.key.key == SDLK_F5) {
                            app.load_scene_file(app.resolve_yaml_path(), false);
                        } else if (ev.key.key == SDLK_ESCAPE) {
                            app.show_yaml_dropdown = false;
                        } else if (ui.input.ctrl_down && (ev.key.key == SDLK_EQUALS || ev.key.key == SDLK_KP_PLUS)) {
                            app.user_zoom = std::clamp(app.user_zoom + 0.10f, 0.70f, 2.00f);
                        } else if (ui.input.ctrl_down && (ev.key.key == SDLK_MINUS || ev.key.key == SDLK_KP_MINUS)) {
                            app.user_zoom = std::clamp(app.user_zoom - 0.10f, 0.70f, 2.00f);
                        } else if (ui.input.ctrl_down && (ev.key.key == SDLK_0 || ev.key.key == SDLK_KP_0)) {
                            app.user_zoom = 1.0f;
                        }
                    }
                    break;
                }
                case SDL_EVENT_KEY_UP: {
                    SDL_Keymod mod = ev.key.mod;
                    ui.input.shift_down = (mod & SDL_KMOD_SHIFT) != 0;
                    ui.input.ctrl_down = (mod & SDL_KMOD_CTRL) != 0;
                    break;
                }
                default:
                    break;
            }
        }

        uint64_t now = SDL_GetTicks();
        double dt_ms = static_cast<double>(now - last_ticks);
        last_ticks = now;
        if (dt_ms > 100.0) dt_ms = 16.67;
        if (dt_ms > 0.1) {
            app.fps = app.fps * 0.9f + static_cast<float>(1000.0 / dt_ms) * 0.1f;
        }
        if (!app.paused) {
            app.elapsed_ms += dt_ms;
        }

        app.check_hot_reload(now);

        app.imu.step(dt_ms * 0.001, app.elapsed_ms);
        app.imu.fill_vars(app.vars, app.elapsed_ms);
        app.scene.evaluate_all(app.vars);
        app.renderer.render(app.scene, app.imu, app.elapsed_ms,
                            app.pipeline_mode, app.debug_overlay,
                            app.use_fixed_point, app.selected_idx, app.use_view_table);

        int out_w = 1440, out_h = 880;
        SDL_GetRenderOutputSize(sdl_renderer, &out_w, &out_h);
        float fw = static_cast<float>(out_w) / effective_scale;
        float fh = static_cast<float>(out_h) / effective_scale;

        SDL_SetRenderDrawColor(sdl_renderer, 14, 17, 23, 255);
        SDL_RenderClear(sdl_renderer);

        ui.begin_frame();

        const float top_h = 44.0f;
        const float left_w = std::clamp(fw * 0.22f, 270.0f, 330.0f);
        const float right_w = std::clamp(fw * 0.28f, 340.0f, 440.0f);
        const float center_w = std::max(320.0f, fw - left_w - right_w);

        UiInput saved_input = ui.input;
        if (app.show_yaml_dropdown && app.yaml_dropdown_rect.contains(saved_input.mouse_x, saved_input.mouse_y)) {
            ui.input.left_pressed = false;
            ui.input.right_pressed = false;
            ui.input.wheel_y = 0.0f;
        }

        draw_top_bar(ui, {0, 0, fw, top_h}, app);
        draw_left_sidebar(ui, {0, top_h, left_w, fh - top_h}, app);
        draw_device_workspace(ui, sdl_renderer, screen_tex, {left_w, top_h, center_w, fh - top_h}, app);
        draw_inspector(ui, {left_w + center_w, top_h, right_w, fh - top_h}, app);

        ui.input = saved_input;
        if (app.show_yaml_dropdown) {
            draw_yaml_dropdown_popup(ui, app);
            if (ui.input.left_pressed && !app.yaml_dropdown_opened_this_frame &&
                !app.yaml_dropdown_rect.contains(ui.input.mouse_x, ui.input.mouse_y)) {
                app.show_yaml_dropdown = false;
            }
        }

        if (!app.toast_msg.empty() && SDL_GetTicks() < app.toast_until_ms) {
            int tw = ui.measure_text(app.toast_msg, false, false) + 28;
            RectF tr{left_w + (center_w - tw) * 0.5f, top_h + 14.0f, static_cast<float>(tw), 32.0f};
            ui.fill_rect(tr, {28, 42, 62, 240});
            ui.stroke_rect(tr, {86, 172, 255, 255});
            ui.draw_text_clipped(tr, app.toast_msg, {236, 246, 255, 255}, false, false, true);
        }

        ui.end_frame();
        SDL_RenderPresent(sdl_renderer);
    }

    ui.shutdown();
    SDL_DestroyTexture(screen_tex);
    SDL_DestroyRenderer(sdl_renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
