#pragma once

#include <SDL3/SDL.h>

#include <functional>
#include <string>
#include <vector>

#include "gui/fontbook.hpp"
#include "gui/ui.hpp"

namespace ide {

// What the chip window shows about one chip target.
struct ChipCard {
    std::string name;       // target name, as in targets/
    std::string vendor;
    std::string family;
    std::string mcu;
    std::string core;
    std::vector<std::string> regions; // "FLASH 64 КБ по 0x08000000"
    std::vector<std::string> probes;  // programmers from the target
    std::string sdk;                  // status line for the SDK
    std::string toolchain;            // status line for the compiler
    std::string provenance;           // where the chip data come from
};

// A separate window for choosing a chip for a new project: the chips grouped by
// vendor and family, a search field, and a card of the selected chip.
class ChipWindow {
public:
    using Create = std::function<void(const std::string& name)>;

    bool open(const ui::Palette& palette, const ui::Fonts& fonts);
    void close();
    bool is_open() const { return window_ != nullptr; }
    SDL_Window* window() const { return window_; }
    bool close_requested() const { return close_requested_; }
    void clear_close_request() { close_requested_ = false; }
    void set_palette(const ui::Palette& palette) { ctx_.palette = palette; }

    void set_chips(std::vector<ChipCard> chips);
    void set_create(Create create) { create_ = std::move(create); }
    void select(const std::string& name);

    void handle_event(const SDL_Event& e);
    void frame();
    bool save_screenshot(const std::string& path);

private:
    struct Row {
        ui::Rect rect;
        int chip = -1; // index into chips_, -1 for a group header
    };

    void draw_header();
    void draw_list();
    void draw_card();
    void draw_status();
    bool matches(const ChipCard& c) const;

    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    int width_ = 980;
    int height_ = 620;
    bool close_requested_ = false;

    ui::Context ctx_;
    ui::Fonts fonts_;
    Create create_;
    std::vector<ChipCard> chips_;
    std::string query_;
    int selected_ = -1;
    float scroll_ = 0.0f;
    std::vector<Row> rows_;
    ui::Rect create_button_;
    // list cache
    std::string built_query_;
    float built_scroll_ = -99999.0f;
    int built_w_ = 0;
    int built_h_ = 0;
};

} // namespace ide
