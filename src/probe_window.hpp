#pragma once

#include <SDL3/SDL.h>

#include <cstddef>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "gui/fontbook.hpp"
#include "gui/ui.hpp"
#include "probe.hpp"

namespace ide {

// A separate window with the connected programmers and serial ports.
// A click on a programmer selects it for flashing; "Обновить" rescans.
class ProbeWindow {
public:
    using Select = std::function<void(const probe::Programmer& programmer)>;
    using Refresh = std::function<void()>;

    bool open(const ui::Palette& palette, const ui::Fonts& fonts);
    void close();
    bool is_open() const { return window_ != nullptr; }
    SDL_Window* window() const { return window_; }
    bool close_requested() const { return close_requested_; }
    void clear_close_request() { close_requested_ = false; }
    void set_palette(const ui::Palette& palette) { ctx_.palette = palette; }

    void set_select(Select select) { select_ = std::move(select); }
    void set_refresh(Refresh refresh) { refresh_ = std::move(refresh); }
    void set_list(std::vector<probe::Programmer> programmers, std::vector<std::string> ports);
    void set_selected(const std::string& serial, const std::string& port);

    void handle_event(const SDL_Event& e);
    void frame();
    bool save_screenshot(const std::string& path);

private:
    void draw_header();
    void draw_status();
    void draw_list();

    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    int width_ = 760;
    int height_ = 480;
    bool close_requested_ = false;

    ui::Context ctx_;
    ui::Fonts fonts_;
    Select select_;
    Refresh refresh_;
    std::vector<probe::Programmer> programmers_;
    std::vector<std::string> ports_;
    std::string selected_serial_;
    std::string selected_port_;
    std::vector<std::pair<ui::Rect, std::size_t>> rows_;
};

} // namespace ide
