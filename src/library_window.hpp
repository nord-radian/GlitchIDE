#pragma once

#include <SDL3/SDL.h>

#include <cstddef>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "gui/fontbook.hpp"
#include "gui/line_edit.hpp"
#include "gui/ui.hpp"
#include "library.hpp"

namespace ide {

class LibraryWindow {
public:
    using Action = std::function<void()>;
    using Select = std::function<void(std::size_t)>;

    bool open(const ui::Palette& palette, const ui::Fonts& fonts);
    void close();
    bool is_open() const { return window_ != nullptr; }
    SDL_Window* window() const { return window_; }
    bool close_requested() const { return close_requested_; }
    void clear_close_request() { close_requested_ = false; }
    void set_palette(const ui::Palette& palette) { ctx_.palette = palette; }

    void set_libraries(std::vector<library::Library> libs);
    void set_status(const std::string& text, bool error = false);
    void set_project_name(const std::string& name) { project_name_ = name; }

    void set_on_add_folder(Action cb) { on_add_folder_ = std::move(cb); }
    void set_on_add_zip(Action cb) { on_add_zip_ = std::move(cb); }
    void set_on_add_url(Action cb) { on_add_url_ = std::move(cb); }
    void set_on_remove(Action cb) { on_remove_ = std::move(cb); }
    void set_on_toggle(Action cb) { on_toggle_ = std::move(cb); }
    void set_on_refresh(Action cb) { on_refresh_ = std::move(cb); }
    void set_on_open_folder(Action cb) { on_open_folder_ = std::move(cb); }
    void set_on_reinstall(Action cb) { on_reinstall_ = std::move(cb); }

    std::size_t selected() const { return selected_; }
    bool has_selection() const { return selected_ < libs_.size(); }
    const library::Library* selected_lib() const { return has_selection() ? &libs_[selected_] : nullptr; }

    std::string url_input() const { return url_.text(); }
    std::string name_input() const { return name_.text(); }
    std::string version_input() const { return version_.text(); }
    std::string sha256_input() const { return sha256_.text(); }
    void set_url_input(const std::string& v) { url_.set(v); }
    void set_name_input(const std::string& v) { name_.set(v); }
    void set_version_input(const std::string& v) { version_.set(v); }
    void set_sha256_input(const std::string& v) { sha256_.set(v); }

    void handle_event(const SDL_Event& e);
    void frame();
    bool save_screenshot(const std::string& path);

private:
    void draw();
    void draw_input(ui::Rect r, const std::string& id, const std::string& label, ui::LineEdit& edit);

    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    int width_ = 920;
    int height_ = 560;
    bool close_requested_ = false;

    ui::Context ctx_;
    ui::Fonts fonts_;
    std::vector<library::Library> libs_;
    std::size_t selected_ = static_cast<std::size_t>(-1);
    float scroll_ = 0.0f;
    std::string status_;
    bool status_error_ = false;
    std::string project_name_;

    ui::LineEdit url_;
    ui::LineEdit name_;
    ui::LineEdit version_;
    ui::LineEdit sha256_;
    std::string focus_ = "url";

    Action on_add_folder_;
    Action on_add_zip_;
    Action on_add_url_;
    Action on_remove_;
    Action on_toggle_;
    Action on_refresh_;
    Action on_open_folder_;
    Action on_reinstall_;
};

} // namespace ide
