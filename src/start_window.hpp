#pragma once

#include <SDL3/SDL.h>

#include <cstddef>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "gui/fontbook.hpp"
#include "gui/ui.hpp"

namespace ide {

// Startup / project picker window. Shows recent projects and lets the user
// open or create one. It does not own project logic; App wires callbacks.
class StartWindow {
public:
    struct Entry {
        std::string path;
        bool exists = false;
    };

    using Action = std::function<void()>;
    using OpenPath = std::function<void(const std::string&)>;
    using SetBool = std::function<void(bool)>;

    bool open(const ui::Palette& palette, const ui::Fonts& fonts);
    void close();
    bool is_open() const { return window_ != nullptr; }
    SDL_Window* window() const { return window_; }
    bool close_requested() const { return close_requested_; }
    void clear_close_request() { close_requested_ = false; }
    void set_palette(const ui::Palette& palette) { ctx_.palette = palette; }

    void set_entries(std::vector<Entry> entries);
    void set_open_last(bool value) { open_last_ = value; }

    void set_on_open(OpenPath cb) { on_open_ = std::move(cb); }
    void set_on_new(Action cb) { on_new_ = std::move(cb); }
    void set_on_open_folder(Action cb) { on_open_folder_ = std::move(cb); }
    void set_on_remove(OpenPath cb) { on_remove_ = std::move(cb); }
    void set_on_toggle_open_last(SetBool cb) { on_toggle_open_last_ = std::move(cb); }

    void handle_event(const SDL_Event& e);
    void frame();
    bool save_screenshot(const std::string& path);

private:
    void draw();
    void open_selected();

    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    int width_ = 780;
    int height_ = 520;
    bool close_requested_ = false;

    ui::Context ctx_;
    ui::Fonts fonts_;
    std::vector<Entry> entries_;
    int selected_ = -1;
    float scroll_ = 0.0f;
    bool open_last_ = false;
    Uint64 last_click_ticks_ = 0;
    int last_click_index_ = -1;

    OpenPath on_open_;
    Action on_new_;
    Action on_open_folder_;
    OpenPath on_remove_;
    SetBool on_toggle_open_last_;
};

} // namespace ide
