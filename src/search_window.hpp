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
#include "search.hpp"

namespace ide {

class SearchWindow {
public:
    using SearchAction = std::function<void(const std::string& query, bool case_sensitive)>;
    using OpenAction = std::function<void(const search::Match& match)>;

    bool open(const ui::Palette& palette, const ui::Fonts& fonts);
    void close();
    bool is_open() const { return window_ != nullptr; }
    SDL_Window* window() const { return window_; }
    bool close_requested() const { return close_requested_; }
    void clear_close_request() { close_requested_ = false; }
    void set_palette(const ui::Palette& palette) { ctx_.palette = palette; }

    void set_on_search(SearchAction cb) { on_search_ = std::move(cb); }
    void set_on_open(OpenAction cb) { on_open_ = std::move(cb); }

    void set_results(std::vector<search::Match> matches, bool truncated, std::size_t files_scanned);
    void set_status(const std::string& text, bool error = false);

    std::string query() const { return query_.text(); }
    bool case_sensitive() const { return case_sensitive_; }

    void handle_event(const SDL_Event& e);
    void frame();

private:
    void draw();
    void run_search();
    void open_selected();

    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    int width_ = 900;
    int height_ = 560;
    bool close_requested_ = false;

    ui::Context ctx_;
    ui::Fonts fonts_;

    ui::LineEdit query_;
    bool case_sensitive_ = false;
    bool query_focused_ = true;

    std::vector<search::Match> matches_;
    bool truncated_ = false;
    std::size_t files_scanned_ = 0;
    int selected_ = -1;
    int scroll_ = 0;
    std::string status_;
    bool status_error_ = false;

    std::vector<std::pair<ui::Rect, int>> rows_;

    SearchAction on_search_;
    OpenAction on_open_;
};

} // namespace ide
