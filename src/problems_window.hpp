#pragma once

#include <SDL3/SDL.h>

#include <cstddef>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "gui/fontbook.hpp"
#include "gui/ui.hpp"
#include "lsp.hpp"

namespace ide {

// A separate window with the clangd diagnostics of the project: file, line and
// message. A click opens the place in the editor.
class ProblemsWindow {
public:
    using Select = std::function<void(const lsp::Diagnostic&)>;

    bool open(const ui::Palette& palette, const ui::Fonts& fonts);
    void close();
    bool is_open() const { return window_ != nullptr; }
    SDL_Window* window() const { return window_; }
    bool close_requested() const { return close_requested_; }
    void clear_close_request() { close_requested_ = false; }
    void set_palette(const ui::Palette& palette) { ctx_.palette = palette; }

    void set_select(Select select) { select_ = std::move(select); }
    void set_list(std::vector<lsp::Diagnostic> diagnostics);
    std::size_t count() const { return diagnostics_.size(); }

    void handle_event(const SDL_Event& e);
    void frame();

private:
    void draw_header();
    void draw_list();
    void draw_status();

    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    int width_ = 820;
    int height_ = 480;
    bool close_requested_ = false;

    ui::Context ctx_;
    ui::Fonts fonts_;
    Select select_;
    std::vector<lsp::Diagnostic> diagnostics_;
    int scroll_ = 0;
    std::vector<std::pair<ui::Rect, std::size_t>> rows_;
};

} // namespace ide
