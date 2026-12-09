#pragma once

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace pollux {

struct Color {
    uint8_t r = 255, g = 255, b = 255, a = 255;
};

struct RectF {
    float x = 0, y = 0, w = 0, h = 0;
    bool contains(float px, float py) const {
        return px >= x && px < x + w && py >= y && py < y + h;
    }
    SDL_FRect to_sdl() const { return {x, y, w, h}; }
    SDL_Rect to_clip() const {
        int x0 = static_cast<int>(std::floor(x));
        int y0 = static_cast<int>(std::floor(y));
        int x1 = static_cast<int>(std::ceil(x + (w < 0 ? 0 : w)));
        int y1 = static_cast<int>(std::ceil(y + (h < 0 ? 0 : h)));
        return {x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0)};
    }
};

struct UiInput {
    float mouse_x = 0.0f;
    float mouse_y = 0.0f;
    float mouse_dx = 0.0f;
    float mouse_dy = 0.0f;
    float wheel_y = 0.0f;
    bool left_down = false;
    bool left_pressed = false;
    bool left_released = false;
    bool right_down = false;
    bool right_pressed = false;
    bool right_released = false;
    bool shift_down = false;
    bool ctrl_down = false;

    std::string text_entered;
    std::vector<SDL_Keycode> keys_pressed;

    void begin_frame() {
        mouse_dx = 0.0f;
        mouse_dy = 0.0f;
        wheel_y = 0.0f;
        left_pressed = false;
        left_released = false;
        right_pressed = false;
        right_released = false;
        text_entered.clear();
        keys_pressed.clear();
    }
};

class UiKit {
public:
    bool init(SDL_Window* window, SDL_Renderer* renderer, float initial_dpi_scale = 1.0f);
    void set_dpi_scale(float scale);
    float dpi_scale() const { return dpi_scale_; }
    void shutdown();

    void begin_frame();
    void end_frame();

    // Drawing primitives
    void fill_rect(RectF r, Color c);
    void stroke_rect(RectF r, Color c);
    void draw_line(float x1, float y1, float x2, float y2, Color c);
    void draw_circle_outline(float cx, float cy, float radius, int segs, Color c);
    void fill_circle(float cx, float cy, float radius, int segs, Color c);
    void push_clip(RectF r);
    void pop_clip();

    // Text rendering (cached)
    void draw_text(float x, float y, const std::string& text, Color c, bool small_font = false, bool mono = false);
    void draw_text_clipped(RectF box, const std::string& text, Color c, bool small_font = false, bool mono = false, bool center_x = false);
    int measure_text(const std::string& text, bool small_font = false, bool mono = false);
    float small_line_height(bool mono = true) const;

    // Widgets
    bool button(RectF r, const std::string& label, bool active = false, Color accent = {74, 158, 255, 255}, bool small_font = false);
    bool toggle_chip(RectF r, const std::string& label, bool& value, Color accent = {74, 158, 255, 255});
    bool slider_float(const std::string& id, RectF r, double& value, double min_v, double max_v, Color fill_col = {74, 158, 255, 255});

    // Editable text box; returns true if text was modified this frame
    bool text_input(const std::string& id,
                    RectF r,
                    std::string& text,
                    const std::string& placeholder,
                    bool mono = true,
                    bool has_error = false,
                    bool allow_multiline = false);

    // Numeric input helper (formatted double, edits on Enter/blur)
    bool number_input(const std::string& id, RectF r, double& value, double min_v, double max_v);

    // Focus management for inserting ${var} chips into active expression box
    const std::string& focused_id() const { return focused_id_; }
    void set_focus(const std::string& id, size_t cursor_pos);
    void clear_focus();
    bool has_focus() const { return !focused_id_.empty(); }
    void queue_insert_text(const std::string& snippet);

    UiInput input;

private:
    struct CachedTex {
        SDL_Texture* tex = nullptr;
        int w = 0;
        int h = 0;
        uint64_t last_used = 0;
    };

    bool reload_fonts();
    void close_fonts();
    void clear_text_cache();
    TTF_Font* pick_font(bool small_font, bool mono) const;
    CachedTex* get_text_tex(const std::string& text, Color c, bool small_font, bool mono);
    void prune_cache();

    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    float dpi_scale_ = 1.0f;
    std::string cn_font_path_;
    std::string mono_font_path_;
    TTF_Font* font_ui_ = nullptr;
    TTF_Font* font_small_ = nullptr;
    TTF_Font* font_mono_ = nullptr;
    TTF_Font* font_mono_small_ = nullptr;
    TTF_Font* font_cn_fallback_ = nullptr;
    TTF_Font* font_cn_small_fallback_ = nullptr;

    std::unordered_map<std::string, CachedTex> text_cache_;
    uint64_t frame_counter_ = 0;

    std::string active_slider_id_;
    std::string focused_id_;
    size_t cursor_pos_ = 0;
    size_t sel_anchor_ = 0;
    bool dragging_text_sel_ = false;
    float active_text_scroll_x_ = 0.0f;
    bool focus_claimed_this_frame_ = false;
    std::string queued_insert_;

    // Temporary editing buffer for number_input widgets
    std::unordered_map<std::string, std::string> num_edit_buf_;
    std::vector<SDL_Rect> clip_stack_;
};

} // namespace pollux
