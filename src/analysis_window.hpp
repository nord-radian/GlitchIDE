#pragma once

#include <SDL3/SDL.h>

#include <string>
#include <utility>
#include <vector>

#include "analysis.hpp"
#include "gui/fontbook.hpp"
#include "gui/ui.hpp"

namespace ide {

// A separate window with the memory map and the disassembly of the last build.
class AnalysisWindow {
public:
    static constexpr int kTabMemory = 0;
    static constexpr int kTabDisasm = 1;

    bool open(const ui::Palette& palette, const ui::Fonts& fonts);
    void close();
    bool is_open() const { return window_ != nullptr; }
    SDL_Window* window() const { return window_; }
    bool close_requested() const { return close_requested_; }
    void clear_close_request() { close_requested_ = false; }

    void handle_event(const SDL_Event& e);
    void frame();
    bool save_screenshot(const std::string& path);

    void set_palette(const ui::Palette& palette) { ctx_.palette = palette; }
    void set_report(const std::string& target, analysis::Report report);
    void set_disassembly(analysis::Disassembly disasm);
    void clear_disassembly();
    void set_disasm_loading(bool loading) { disasm_loading_ = loading; }
    bool has_disasm() const { return has_disasm_; }
    bool disasm_loading() const { return disasm_loading_; }

    int tab() const { return tab_; }
    const std::string& filter() const { return filter_; }
    int top_line() const { return top_line_; }
    const std::vector<std::pair<ui::Rect, std::size_t>>& function_rows() const { return func_hits_; }
    void select_tab(int tab) { tab_ = tab; }
    ui::Rect tab_rect(int tab) const { return tabs_[tab]; }

private:
    void draw_header();
    void draw_status();
    void draw_memory(const ui::Rect& area);
    void draw_disasm(const ui::Rect& area);
    void set_clip(const ui::Rect& r);
    void clear_clip();

    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    int width_ = 1100;
    int height_ = 720;
    bool close_requested_ = false;

    ui::Context ctx_;
    ui::Fonts fonts_;
    ui::Rect tabs_[2];

    std::string target_;
    analysis::Report report_;
    bool has_report_ = false;
    analysis::Disassembly disasm_;
    bool has_disasm_ = false;
    bool disasm_loading_ = false;

    int tab_ = kTabMemory;
    float mem_scroll_ = 0.0f;
    float mem_height_ = 0.0f;
    int top_line_ = 0;
    float func_scroll_ = 0.0f;
    std::string filter_;
    std::vector<std::pair<ui::Rect, std::size_t>> func_hits_;
};

} // namespace ide
