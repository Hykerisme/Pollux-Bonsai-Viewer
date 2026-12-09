#include "ui_kit.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <sstream>

namespace pollux {

namespace {

constexpr float kPiF = 3.14159265358979323846f;

std::string find_existing_font(const std::vector<const char*>& candidates) {
    for (const char* p : candidates) {
        if (std::filesystem::exists(p)) {
            return p;
        }
    }
    return {};
}

// UTF-8 helpers so backspace / arrow keys never split multi-byte Chinese characters
size_t utf8_prev_char(const std::string& s, size_t idx) {
    if (idx == 0) return 0;
    if (idx > s.size()) idx = s.size();
    --idx;
    while (idx > 0 && (static_cast<unsigned char>(s[idx]) & 0xC0) == 0x80) {
        --idx;
    }
    return idx;
}

size_t utf8_next_char(const std::string& s, size_t idx) {
    if (idx >= s.size()) return s.size();
    ++idx;
    while (idx < s.size() && (static_cast<unsigned char>(s[idx]) & 0xC0) == 0x80) {
        ++idx;
    }
    return idx;
}

std::string format_number_clean(double v) {
    if (std::fabs(v) < 1e-6) v = 0.0;
    char buf[64];
    if (std::fabs(v - std::round(v)) < 1e-4) {
        std::snprintf(buf, sizeof(buf), "%.0f", std::round(v));
    } else {
        std::snprintf(buf, sizeof(buf), "%.2f", v);
        // Strip trailing zeros after decimal
        std::string s(buf);
        while (s.size() > 1 && s.back() == '0') s.pop_back();
        if (!s.empty() && s.back() == '.') s.pop_back();
        return s;
    }
    return buf;
}

} // namespace

bool UiKit::init(SDL_Window* window, SDL_Renderer* renderer, float initial_dpi_scale) {
    window_ = window;
    renderer_ = renderer;
    dpi_scale_ = std::clamp(initial_dpi_scale, 0.5f, 4.0f);
    if (!TTF_Init()) {
        return false;
    }

    cn_font_path_ = find_existing_font({
        "C:/Windows/Fonts/msyh.ttc",
        "C:/Windows/Fonts/msyh.ttf",
        "C:/Windows/Fonts/simhei.ttf",
        "C:/Windows/Fonts/segoeui.ttf",
        "C:/Windows/Fonts/arial.ttf"
    });
    mono_font_path_ = find_existing_font({
        "C:/Windows/Fonts/consola.ttf",
        "C:/Windows/Fonts/lucon.ttf",
        "C:/Windows/Fonts/cour.ttf"
    });
    if (mono_font_path_.empty()) mono_font_path_ = cn_font_path_;

    return reload_fonts();
}

void UiKit::clear_text_cache() {
    for (auto& kv : text_cache_) {
        if (kv.second.tex) SDL_DestroyTexture(kv.second.tex);
    }
    text_cache_.clear();
}

void UiKit::close_fonts() {
    if (font_mono_) TTF_CloseFont(font_mono_);
    if (font_mono_small_) TTF_CloseFont(font_mono_small_);
    if (font_cn_fallback_) TTF_CloseFont(font_cn_fallback_);
    if (font_cn_small_fallback_) TTF_CloseFont(font_cn_small_fallback_);
    if (font_ui_) TTF_CloseFont(font_ui_);
    if (font_small_) TTF_CloseFont(font_small_);
    font_ui_ = font_small_ = font_mono_ = font_mono_small_ = nullptr;
    font_cn_fallback_ = font_cn_small_fallback_ = nullptr;
}

bool UiKit::reload_fonts() {
    clear_text_cache();
    close_fonts();

    const float s = dpi_scale_;
    if (!cn_font_path_.empty()) {
        font_ui_ = TTF_OpenFont(cn_font_path_.c_str(), 14.0f * s);
        font_small_ = TTF_OpenFont(cn_font_path_.c_str(), 12.0f * s);
        font_cn_fallback_ = TTF_OpenFont(cn_font_path_.c_str(), 13.5f * s);
        font_cn_small_fallback_ = TTF_OpenFont(cn_font_path_.c_str(), 11.5f * s);
    }
    if (!mono_font_path_.empty()) {
        font_mono_ = TTF_OpenFont(mono_font_path_.c_str(), 13.5f * s);
        font_mono_small_ = TTF_OpenFont(mono_font_path_.c_str(), 11.5f * s);
        if (font_mono_ && font_cn_fallback_) {
            TTF_AddFallbackFont(font_mono_, font_cn_fallback_);
        }
        if (font_mono_small_ && font_cn_small_fallback_) {
            TTF_AddFallbackFont(font_mono_small_, font_cn_small_fallback_);
        }
    }
    if (!font_ui_) font_ui_ = font_mono_;
    if (!font_small_) font_small_ = font_mono_small_;

    return font_ui_ != nullptr;
}

void UiKit::set_dpi_scale(float scale) {
    float clamped = std::clamp(scale, 0.5f, 4.0f);
    if (std::fabs(clamped - dpi_scale_) > 0.01f) {
        dpi_scale_ = clamped;
        reload_fonts();
    }
}

void UiKit::shutdown() {
    clear_text_cache();
    close_fonts();
    TTF_Quit();
}

void UiKit::begin_frame() {
    ++frame_counter_;
    focus_claimed_this_frame_ = false;
    if (!input.left_down) {
        active_slider_id_.clear();
        dragging_text_sel_ = false;
    }
}

void UiKit::end_frame() {
    // If user clicked somewhere that didn't claim focus, unfocus text box
    if (input.left_pressed && !focus_claimed_this_frame_) {
        clear_focus();
    }
    queued_insert_.clear();
    if (text_cache_.size() > 700) {
        prune_cache();
    }
}

void UiKit::set_focus(const std::string& id, size_t cursor_pos) {
    focused_id_ = id;
    cursor_pos_ = cursor_pos;
    sel_anchor_ = cursor_pos;
    active_text_scroll_x_ = 0.0f;
    focus_claimed_this_frame_ = true;
    if (window_ && !SDL_TextInputActive(window_)) {
        SDL_StartTextInput(window_);
    }
}

void UiKit::clear_focus() {
    dragging_text_sel_ = false;
    if (!focused_id_.empty()) {
        focused_id_.clear();
        if (window_ && SDL_TextInputActive(window_)) {
            SDL_StopTextInput(window_);
        }
    }
}

float UiKit::small_line_height(bool mono) const {
    TTF_Font* f = pick_font(true, mono);
    return f ? (static_cast<float>(TTF_GetFontHeight(f)) / dpi_scale_) : 14.0f;
}

void UiKit::queue_insert_text(const std::string& snippet) {
    if (!focused_id_.empty()) {
        queued_insert_ += snippet;
        focus_claimed_this_frame_ = true;
    }
}

void UiKit::fill_rect(RectF r, Color c) {
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer_, c.r, c.g, c.b, c.a);
    SDL_FRect sr = r.to_sdl();
    SDL_RenderFillRect(renderer_, &sr);
}

void UiKit::stroke_rect(RectF r, Color c) {
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer_, c.r, c.g, c.b, c.a);
    SDL_FRect sr = r.to_sdl();
    SDL_RenderRect(renderer_, &sr);
}

void UiKit::draw_line(float x1, float y1, float x2, float y2, Color c) {
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer_, c.r, c.g, c.b, c.a);
    SDL_RenderLine(renderer_, x1, y1, x2, y2);
}

void UiKit::draw_circle_outline(float cx, float cy, float radius, int segs, Color c) {
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer_, c.r, c.g, c.b, c.a);
    std::vector<SDL_FPoint> pts(segs + 1);
    for (int i = 0; i <= segs; ++i) {
        float a = (2.0f * kPiF * i) / segs;
        pts[i] = {cx + std::cos(a) * radius, cy + std::sin(a) * radius};
    }
    SDL_RenderLines(renderer_, pts.data(), static_cast<int>(pts.size()));
}

void UiKit::fill_circle(float cx, float cy, float radius, int segs, Color c) {
    SDL_FColor fc{c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, c.a / 255.0f};
    std::vector<SDL_Vertex> verts;
    verts.reserve(segs + 2);
    verts.push_back({{cx, cy}, fc, {0, 0}});
    for (int i = 0; i <= segs; ++i) {
        float a = (2.0f * kPiF * i) / segs;
        verts.push_back({{cx + std::cos(a) * radius, cy + std::sin(a) * radius}, fc, {0, 0}});
    }
    std::vector<int> indices;
    indices.reserve(segs * 3);
    for (int i = 0; i < segs; ++i) {
        indices.push_back(0);
        indices.push_back(i + 1);
        indices.push_back(i + 2);
    }
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
    SDL_RenderGeometry(renderer_, nullptr, verts.data(), static_cast<int>(verts.size()),
                       indices.data(), static_cast<int>(indices.size()));
}

void UiKit::push_clip(RectF r) {
    SDL_Rect nr = r.to_clip();
    if (!clip_stack_.empty()) {
        SDL_Rect prev = clip_stack_.back();
        int x0 = std::max(prev.x, nr.x);
        int y0 = std::max(prev.y, nr.y);
        int x1 = std::min(prev.x + prev.w, nr.x + nr.w);
        int y1 = std::min(prev.y + prev.h, nr.y + nr.h);
        nr = {x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0)};
    }
    clip_stack_.push_back(nr);
    SDL_SetRenderClipRect(renderer_, &nr);
}

void UiKit::pop_clip() {
    if (!clip_stack_.empty()) clip_stack_.pop_back();
    if (clip_stack_.empty()) {
        SDL_SetRenderClipRect(renderer_, nullptr);
    } else {
        SDL_SetRenderClipRect(renderer_, &clip_stack_.back());
    }
}

TTF_Font* UiKit::pick_font(bool small_font, bool mono) const {
    if (mono) {
        return small_font ? (font_mono_small_ ? font_mono_small_ : font_small_)
                          : (font_mono_ ? font_mono_ : font_ui_);
    }
    return small_font ? (font_small_ ? font_small_ : font_ui_) : font_ui_;
}

UiKit::CachedTex* UiKit::get_text_tex(const std::string& text, Color c, bool small_font, bool mono) {
    if (text.empty()) return nullptr;
    char key_hdr[32];
    std::snprintf(key_hdr, sizeof(key_hdr), "%d%d_%02x%02x%02x%02x|",
                  small_font ? 1 : 0, mono ? 1 : 0, c.r, c.g, c.b, c.a);
    std::string key = std::string(key_hdr) + text;

    auto it = text_cache_.find(key);
    if (it != text_cache_.end()) {
        it->second.last_used = frame_counter_;
        return &it->second;
    }

    TTF_Font* f = pick_font(small_font, mono);
    if (!f) return nullptr;

    SDL_Color sc{c.r, c.g, c.b, c.a};
    SDL_Surface* surf = TTF_RenderText_Blended(f, text.c_str(), 0, sc);
    if (!surf) return nullptr;

    SDL_Texture* tex = SDL_CreateTextureFromSurface(renderer_, surf);
    int w = surf->w;
    int h = surf->h;
    SDL_DestroySurface(surf);
    if (!tex) return nullptr;

    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_NEAREST);
    auto [ins_it, _] = text_cache_.emplace(std::move(key), CachedTex{tex, w, h, frame_counter_});
    return &ins_it->second;
}

void UiKit::prune_cache() {
    for (auto it = text_cache_.begin(); it != text_cache_.end();) {
        if (frame_counter_ - it->second.last_used > 120) {
            if (it->second.tex) SDL_DestroyTexture(it->second.tex);
            it = text_cache_.erase(it);
        } else {
            ++it;
        }
    }
}

int UiKit::measure_text(const std::string& text, bool small_font, bool mono) {
    if (text.empty()) return 0;
    TTF_Font* f = pick_font(small_font, mono);
    if (!f) return 0;
    int w = 0, h = 0;
    TTF_GetStringSize(f, text.c_str(), 0, &w, &h);
    return static_cast<int>(std::ceil(static_cast<float>(w) / dpi_scale_));
}

void UiKit::draw_text(float x, float y, const std::string& text, Color c, bool small_font, bool mono) {
    CachedTex* ct = get_text_tex(text, c, small_font, mono);
    if (!ct) return;
    float lw = static_cast<float>(ct->w) / dpi_scale_;
    float lh = static_cast<float>(ct->h) / dpi_scale_;
    float px = std::round(x * dpi_scale_) / dpi_scale_;
    float py = std::round(y * dpi_scale_) / dpi_scale_;
    SDL_FRect dst{px, py, lw, lh};
    SDL_RenderTexture(renderer_, ct->tex, nullptr, &dst);
}

void UiKit::draw_text_clipped(RectF box, const std::string& text, Color c, bool small_font, bool mono, bool center_x) {
    CachedTex* ct = get_text_tex(text, c, small_font, mono);
    if (!ct) return;
    push_clip(box);
    float lw = static_cast<float>(ct->w) / dpi_scale_;
    float lh = static_cast<float>(ct->h) / dpi_scale_;
    float tx = center_x ? (box.x + (box.w - lw) * 0.5f) : (box.x + 4.0f);
    float ty = box.y + (box.h - lh) * 0.5f;
    float px = std::round(tx * dpi_scale_) / dpi_scale_;
    float py = std::round(ty * dpi_scale_) / dpi_scale_;
    SDL_FRect dst{px, py, lw, lh};
    SDL_RenderTexture(renderer_, ct->tex, nullptr, &dst);
    pop_clip();
}

bool UiKit::button(RectF r, const std::string& label, bool active, Color accent, bool small_font) {
    bool hover = r.contains(input.mouse_x, input.mouse_y);
    bool clicked = hover && input.left_pressed;

    Color bg = active ? Color{accent.r, accent.g, accent.b, 210}
                      : (hover ? Color{52, 60, 74, 255} : Color{35, 41, 51, 255});
    Color border = active ? Color{accent.r, accent.g, accent.b, 255}
                          : (hover ? Color{92, 108, 130, 255} : Color{56, 65, 80, 255});
    Color fg = active ? Color{255, 255, 255, 255} : Color{224, 232, 242, 255};

    fill_rect(r, bg);
    stroke_rect(r, border);
    draw_text_clipped(r, label, fg, small_font, false, true);
    return clicked;
}

bool UiKit::toggle_chip(RectF r, const std::string& label, bool& value, Color accent) {
    if (button(r, label, value, accent, true)) {
        value = !value;
        return true;
    }
    return false;
}

bool UiKit::slider_float(const std::string& id, RectF r, double& value, double min_v, double max_v, Color fill_col) {
    bool hover = r.contains(input.mouse_x, input.mouse_y);
    if (hover && input.left_pressed) {
        active_slider_id_ = id;
    }

    bool changed = false;
    if (active_slider_id_ == id && input.left_down) {
        double t = std::clamp(static_cast<double>((input.mouse_x - r.x) / std::max(1.0f, r.w)), 0.0, 1.0);
        double nv = min_v + (max_v - min_v) * t;
        if (std::fabs(nv - value) > 1e-6) {
            value = nv;
            changed = true;
        }
    }

    double norm = (max_v > min_v) ? std::clamp((value - min_v) / (max_v - min_v), 0.0, 1.0) : 0.0;
    fill_rect(r, {24, 29, 37, 255});
    fill_rect({r.x + 1, r.y + 1, static_cast<float>((r.w - 2) * norm), r.h - 2},
              {fill_col.r, fill_col.g, fill_col.b, 165});
    stroke_rect(r, hover || active_slider_id_ == id ? Color{105, 135, 175, 255} : Color{52, 60, 74, 255});

    // Handle bar
    float hx = r.x + static_cast<float>((r.w - 4) * norm);
    fill_rect({hx, r.y + 1, 4.0f, r.h - 2}, {235, 244, 255, 240});
    return changed;
}

bool UiKit::text_input(const std::string& id,
                       RectF r,
                       std::string& text,
                       const std::string& placeholder,
                       bool mono,
                       bool has_error,
                       bool allow_multiline) {
    struct LineSpan {
        size_t start = 0;
        size_t end = 0; // exclusive of '\n'
    };

    auto split_lines = [&](const std::string& s) {
        std::vector<LineSpan> lines;
        size_t start = 0;
        for (size_t i = 0; i < s.size(); ++i) {
            if (s[i] == '\n') {
                lines.push_back({start, i});
                start = i + 1;
            }
        }
        lines.push_back({start, s.size()});
        return lines;
    };

    auto find_line_of_pos = [](const std::vector<LineSpan>& lines, size_t pos) -> size_t {
        for (size_t i = 0; i < lines.size(); ++i) {
            if (pos >= lines[i].start && pos <= lines[i].end) {
                return i;
            }
        }
        return lines.empty() ? 0 : (lines.size() - 1);
    };

    auto hit_test_col = [&](const std::string& line_str, size_t line_start, float rel_x) -> size_t {
        size_t best = 0;
        float best_dist = std::fabs(rel_x);
        size_t pos = 0;
        while (pos < line_str.size()) {
            size_t nxt = utf8_next_char(line_str, pos);
            int w = measure_text(line_str.substr(0, nxt), true, mono);
            float d = std::fabs(rel_x - static_cast<float>(w));
            if (d < best_dist) {
                best_dist = d;
                best = nxt;
            }
            pos = nxt;
        }
        return line_start + best;
    };

    float line_h = small_line_height(mono);
    RectF inner{r.x + 5.0f, r.y + 1.0f, r.w - 10.0f, r.h - 2.0f};
    std::vector<LineSpan> lines = split_lines(text);
    float base_y = (lines.size() <= 1 && !allow_multiline)
                       ? (r.y + (r.h - line_h) * 0.5f)
                       : (lines.size() <= 1 ? (r.y + (r.h - line_h) * 0.5f) : (r.y + 4.0f));

    auto hit_test_pos = [&](float mx, float my, float scroll_x) -> size_t {
        size_t line_idx = 0;
        if (lines.size() > 1) {
            int raw = static_cast<int>(std::floor((my - base_y) / std::max(1.0f, line_h)));
            line_idx = static_cast<size_t>(std::clamp(raw, 0, static_cast<int>(lines.size()) - 1));
        }
        const LineSpan& ls = lines[line_idx];
        float rel_x = mx - inner.x + scroll_x;
        return hit_test_col(text.substr(ls.start, ls.end - ls.start), ls.start, rel_x);
    };

    auto erase_selection = [&](std::string& s) -> bool {
        if (sel_anchor_ == cursor_pos_) return false;
        size_t s0 = std::min(sel_anchor_, cursor_pos_);
        size_t s1 = std::max(sel_anchor_, cursor_pos_);
        s0 = std::min(s0, s.size());
        s1 = std::min(s1, s.size());
        if (s1 > s0) {
            s.erase(s0, s1 - s0);
            cursor_pos_ = s0;
            sel_anchor_ = s0;
            return true;
        }
        sel_anchor_ = cursor_pos_;
        return false;
    };

    bool hover = r.contains(input.mouse_x, input.mouse_y);
    bool focused = (focused_id_ == id);

    if (hover && input.left_pressed) {
        if (!focused) {
            set_focus(id, text.size());
            focused = true;
            active_text_scroll_x_ = 0.0f;
        } else {
            focus_claimed_this_frame_ = true;
        }
        size_t pos = hit_test_pos(input.mouse_x, input.mouse_y, active_text_scroll_x_);
        cursor_pos_ = pos;
        if (!input.shift_down) {
            sel_anchor_ = pos;
        }
        dragging_text_sel_ = true;
    }

    if (focused && dragging_text_sel_ && input.left_down) {
        focus_claimed_this_frame_ = true;
        cursor_pos_ = hit_test_pos(input.mouse_x, input.mouse_y, active_text_scroll_x_);
    }

    bool modified = false;
    if (focused) {
        if (cursor_pos_ > text.size()) cursor_pos_ = text.size();
        if (sel_anchor_ > text.size()) sel_anchor_ = text.size();

        // Insert queued snippet from IMU variable chip click
        if (!queued_insert_.empty()) {
            erase_selection(text);
            text.insert(cursor_pos_, queued_insert_);
            cursor_pos_ += queued_insert_.size();
            sel_anchor_ = cursor_pos_;
            queued_insert_.clear();
            modified = true;
        }

        // Typed UTF-8 text (skip if Ctrl is held so control chars never leak in)
        if (!input.ctrl_down && !input.text_entered.empty()) {
            erase_selection(text);
            text.insert(cursor_pos_, input.text_entered);
            cursor_pos_ += input.text_entered.size();
            sel_anchor_ = cursor_pos_;
            modified = true;
        }

        for (SDL_Keycode key : input.keys_pressed) {
            if (input.ctrl_down && key == SDLK_A) {
                sel_anchor_ = 0;
                cursor_pos_ = text.size();
            } else if (input.ctrl_down && key == SDLK_C) {
                if (sel_anchor_ != cursor_pos_) {
                    size_t s0 = std::min(sel_anchor_, cursor_pos_);
                    size_t s1 = std::max(sel_anchor_, cursor_pos_);
                    SDL_SetClipboardText(text.substr(s0, s1 - s0).c_str());
                } else {
                    SDL_SetClipboardText(text.c_str());
                }
            } else if (input.ctrl_down && key == SDLK_X) {
                if (sel_anchor_ != cursor_pos_) {
                    size_t s0 = std::min(sel_anchor_, cursor_pos_);
                    size_t s1 = std::max(sel_anchor_, cursor_pos_);
                    SDL_SetClipboardText(text.substr(s0, s1 - s0).c_str());
                    erase_selection(text);
                } else {
                    SDL_SetClipboardText(text.c_str());
                    text.clear();
                    cursor_pos_ = 0;
                    sel_anchor_ = 0;
                }
                modified = true;
            } else if (input.ctrl_down && key == SDLK_V) {
                if (char* clip = SDL_GetClipboardText()) {
                    std::string s(clip);
                    SDL_free(clip);
                    if (allow_multiline) {
                        // Normalize CRLF / CR -> LF
                        std::string norm;
                        norm.reserve(s.size());
                        for (size_t i = 0; i < s.size(); ++i) {
                            if (s[i] == '\r') {
                                if (i + 1 < s.size() && s[i + 1] == '\n') ++i;
                                norm.push_back('\n');
                            } else {
                                norm.push_back(s[i]);
                            }
                        }
                        s = std::move(norm);
                    } else {
                        s.erase(std::remove(s.begin(), s.end(), '\r'), s.end());
                        s.erase(std::remove(s.begin(), s.end(), '\n'), s.end());
                    }
                    if (!s.empty() || sel_anchor_ != cursor_pos_) {
                        erase_selection(text);
                        text.insert(cursor_pos_, s);
                        cursor_pos_ += s.size();
                        sel_anchor_ = cursor_pos_;
                        modified = true;
                    }
                }
            } else if (key == SDLK_BACKSPACE) {
                if (erase_selection(text)) {
                    modified = true;
                } else if (cursor_pos_ > 0) {
                    size_t prev = utf8_prev_char(text, cursor_pos_);
                    text.erase(prev, cursor_pos_ - prev);
                    cursor_pos_ = prev;
                    sel_anchor_ = prev;
                    modified = true;
                }
            } else if (key == SDLK_DELETE) {
                if (erase_selection(text)) {
                    modified = true;
                } else if (cursor_pos_ < text.size()) {
                    size_t nxt = utf8_next_char(text, cursor_pos_);
                    text.erase(cursor_pos_, nxt - cursor_pos_);
                    sel_anchor_ = cursor_pos_;
                    modified = true;
                }
            } else if (key == SDLK_LEFT) {
                if (!input.shift_down && sel_anchor_ != cursor_pos_) {
                    cursor_pos_ = std::min(sel_anchor_, cursor_pos_);
                    sel_anchor_ = cursor_pos_;
                } else {
                    cursor_pos_ = utf8_prev_char(text, cursor_pos_);
                    if (!input.shift_down) sel_anchor_ = cursor_pos_;
                }
            } else if (key == SDLK_RIGHT) {
                if (!input.shift_down && sel_anchor_ != cursor_pos_) {
                    cursor_pos_ = std::max(sel_anchor_, cursor_pos_);
                    sel_anchor_ = cursor_pos_;
                } else {
                    cursor_pos_ = utf8_next_char(text, cursor_pos_);
                    if (!input.shift_down) sel_anchor_ = cursor_pos_;
                }
            } else if (key == SDLK_HOME) {
                if (input.ctrl_down) {
                    cursor_pos_ = 0;
                } else {
                    auto cur_lines = split_lines(text);
                    size_t li = find_line_of_pos(cur_lines, cursor_pos_);
                    cursor_pos_ = cur_lines[li].start;
                }
                if (!input.shift_down) sel_anchor_ = cursor_pos_;
            } else if (key == SDLK_END) {
                if (input.ctrl_down) {
                    cursor_pos_ = text.size();
                } else {
                    auto cur_lines = split_lines(text);
                    size_t li = find_line_of_pos(cur_lines, cursor_pos_);
                    cursor_pos_ = cur_lines[li].end;
                }
                if (!input.shift_down) sel_anchor_ = cursor_pos_;
            } else if ((key == SDLK_UP || key == SDLK_DOWN) && allow_multiline) {
                auto cur_lines = split_lines(text);
                size_t li = find_line_of_pos(cur_lines, cursor_pos_);
                int col_px = measure_text(text.substr(cur_lines[li].start, cursor_pos_ - cur_lines[li].start), true, mono);
                if (key == SDLK_UP && li > 0) {
                    const auto& target = cur_lines[li - 1];
                    cursor_pos_ = hit_test_col(text.substr(target.start, target.end - target.start), target.start, static_cast<float>(col_px));
                } else if (key == SDLK_DOWN && li + 1 < cur_lines.size()) {
                    const auto& target = cur_lines[li + 1];
                    cursor_pos_ = hit_test_col(text.substr(target.start, target.end - target.start), target.start, static_cast<float>(col_px));
                }
                if (!input.shift_down) sel_anchor_ = cursor_pos_;
            } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                if (allow_multiline && input.shift_down) {
                    erase_selection(text);
                    text.insert(cursor_pos_, 1, '\n');
                    ++cursor_pos_;
                    sel_anchor_ = cursor_pos_;
                    modified = true;
                } else {
                    clear_focus();
                    focused = false;
                    break;
                }
            } else if (key == SDLK_ESCAPE) {
                clear_focus();
                focused = false;
                break;
            }
        }
    }

    // Recompute lines after possible edits
    lines = split_lines(text);
    base_y = (lines.size() <= 1) ? (r.y + (r.h - line_h) * 0.5f) : (r.y + 4.0f);

    Color bg = focused ? Color{20, 26, 36, 255} : Color{25, 30, 38, 255};
    Color border = has_error
                       ? Color{232, 78, 78, 255}
                       : (focused ? Color{86, 172, 255, 255}
                                  : (hover ? Color{78, 92, 112, 255} : Color{50, 58, 70, 255}));
    fill_rect(r, bg);
    stroke_rect(r, border);

    push_clip(inner);

    size_t caret_line = find_line_of_pos(lines, cursor_pos_);
    float scroll_x = 0.0f;
    float scroll_y = 0.0f;
    int caret_px = 0;
    if (focused) {
        const LineSpan& cls = lines[caret_line];
        size_t clamped_pos = std::clamp(cursor_pos_, cls.start, cls.end);
        caret_px = measure_text(text.substr(cls.start, clamped_pos - cls.start), true, mono);
        if (caret_px > inner.w - 6.0f) {
            scroll_x = static_cast<float>(caret_px) - (inner.w - 8.0f);
        }
        active_text_scroll_x_ = scroll_x;

        float caret_top = base_y + static_cast<float>(caret_line) * line_h;
        float caret_bot = caret_top + line_h;
        if (caret_bot > r.y + r.h - 4.0f) {
            scroll_y = caret_bot - (r.y + r.h - 4.0f);
        }
    }

    if (text.empty() && !focused) {
        draw_text(inner.x, base_y, placeholder, {105, 118, 136, 255}, true, mono);
    } else {
        size_t sel_lo = focused ? std::min(sel_anchor_, cursor_pos_) : 0;
        size_t sel_hi = focused ? std::max(sel_anchor_, cursor_pos_) : 0;
        Color fg = has_error ? Color{255, 160, 160, 255} : Color{226, 236, 248, 255};

        for (size_t li = 0; li < lines.size(); ++li) {
            const LineSpan& ls = lines[li];
            float ly = base_y + static_cast<float>(li) * line_h - scroll_y;
            if (ly + line_h < inner.y - 2.0f || ly > inner.y + inner.h + 2.0f) continue;

            std::string line_str = text.substr(ls.start, ls.end - ls.start);

            // Selection highlight for this line
            if (focused && sel_hi > sel_lo && sel_hi >= ls.start && sel_lo <= ls.end) {
                size_t a_pos = std::max(sel_lo, ls.start);
                size_t b_pos = std::min(sel_hi, ls.end);
                float x0 = inner.x + static_cast<float>(measure_text(text.substr(ls.start, a_pos - ls.start), true, mono)) - scroll_x;
                float x1 = inner.x + static_cast<float>(measure_text(text.substr(ls.start, b_pos - ls.start), true, mono)) - scroll_x;
                if (sel_hi > ls.end && li + 1 < lines.size()) {
                    x1 += 5.0f; // visual cue for selected newline
                }
                if (x1 > x0) {
                    fill_rect({x0, ly, x1 - x0, line_h}, {58, 122, 208, 155});
                }
            }

            if (!line_str.empty()) {
                draw_text(inner.x - scroll_x, ly, line_str, fg, true, mono);
            }
        }
    }

    // Blinking caret
    if (focused && ((SDL_GetTicks() / 500) % 2 == 0)) {
        float cx = inner.x + static_cast<float>(caret_px) - scroll_x;
        float cy0 = base_y + static_cast<float>(caret_line) * line_h - scroll_y + 1.0f;
        float cy1 = cy0 + line_h - 2.0f;
        draw_line(cx, cy0, cx, cy1, {110, 195, 255, 255});
    }

    pop_clip();
    return modified;
}

bool UiKit::number_input(const std::string& id, RectF r, double& value, double min_v, double max_v) {
    bool was_focused = (focused_id_ == id);
    std::string& buf = num_edit_buf_[id];
    if (!was_focused) {
        buf = format_number_clean(value);
    }

    bool changed = false;
    bool edited = text_input(id, r, buf, "0", true, false);
    bool is_focused = (focused_id_ == id);

    // Commit immediately while typing if valid number, or on focus exit
    if (edited || (was_focused && !is_focused)) {
        char* end_ptr = nullptr;
        double parsed = std::strtod(buf.c_str(), &end_ptr);
        if (end_ptr != buf.c_str() && std::isfinite(parsed)) {
            double clamped = std::clamp(parsed, min_v, max_v);
            if (std::fabs(clamped - value) > 1e-6) {
                value = clamped;
                changed = true;
            }
        }
    }
    return changed;
}

} // namespace pollux
