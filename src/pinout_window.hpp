#pragma once

#include <SDL3/SDL.h>

#include <cstddef>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "gui/fontbook.hpp"
#include "gui/ui.hpp"
#include "pinout.hpp"
#include "target.hpp"

namespace ide {

class PinoutWindow {
public:
    using SaveFn = std::function<std::string(const pinout::Pinout&)>;
    using GenerateFn = std::function<std::string(const pinout::Pinout&)>;

    bool open(const ui::Palette& palette, const ui::Fonts& fonts);
    void close();
    bool is_open() const { return window_ != nullptr; }
    SDL_Window* window() const { return window_; }
    bool close_requested() const { return close_requested_; }
    void clear_close_request() { close_requested_ = false; }
    void set_palette(const ui::Palette& palette) { ctx_.palette = palette; }

    void set_data(const target::Target& target, pinout::Pinout pinout);
    void set_handlers(SaveFn save, GenerateFn generate) { save_ = std::move(save); generate_ = std::move(generate); }
    const pinout::Pinout& pinout() const { return pinout_; }

    void handle_event(const SDL_Event& e);
    void frame();
    bool save_screenshot(const std::string& path);

private:
    struct Hit { ui::Rect rect; std::size_t index = 0; };

    void draw_header();
    void draw_body();
    void draw_status();
    void ensure_selection();
    pinout::PinAssignment* selected_assignment();
    const target::Pin* selected_def() const;
    void cycle_function(int dir);
    void cycle_mode();
    void cycle_pull();
    void rebuild_status();

    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    int width_ = 980;
    int height_ = 620;
    bool close_requested_ = false;

    ui::Context ctx_;
    ui::Fonts fonts_;
    target::Target target_;
    pinout::Pinout pinout_;
    SaveFn save_;
    GenerateFn generate_;

    int selected_ = 0;
    float scroll_ = 0.0f;
    float detail_scroll_ = 0.0f, detail_limit_ = 0.0f;
    int revealed_ = -1;
    std::string status_;
    std::string issues_text_;
    std::vector<Hit> rows_;
    bool editing_label_ = false;
};

} // namespace ide
