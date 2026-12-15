#pragma once

#include <SDL3/SDL.h>

#include <cstddef>
#include <string>
#include <vector>

#include "gui/fontbook.hpp"
#include "gui/ui.hpp"
#include "svd.hpp"

namespace ide {

// A separate window with the peripherals of the target's SVD: the tree of peripherals on the left,
// the registers of the selected peripheral on the right, and the bit fields of a clicked register below.
class SvdWindow {
public:
    bool open(const ui::Palette& palette, const ui::Fonts& fonts);
    void close();
    bool is_open() const { return window_ != nullptr; }
    SDL_Window* window() const { return window_; }
    bool close_requested() const { return close_requested_; }
    void clear_close_request() { close_requested_ = false; }
    void set_palette(const ui::Palette& palette) { ctx_.palette = palette; }

    // `target` is the name of the chip, `path` the SVD file shown in the status line.
    void set_device(svd::Device device, std::string target, std::string path);
    void select_peripheral(const std::string& name);
    void select_register(const std::string& name);

    void handle_event(const SDL_Event& e);
    void frame();
    bool save_screenshot(const std::string& path);

private:
    struct Row {
        ui::Rect rect;
        int index = -1; // peripheral or register index
    };

    void pick_peripheral(int index);
    void pick_register(int index);
    void draw_header();
    void draw_tree();
    void draw_registers();
    void draw_fields();
    void draw_status();

    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    int width_ = 1000;
    int height_ = 640;
    bool close_requested_ = false;

    ui::Context ctx_;
    ui::Fonts fonts_;
    svd::Device device_;
    std::string target_;
    std::string path_;
    std::string query_;
    int peripheral_ = -1; // index into device_.peripherals
    int register_ = -1;   // index into the registers of the peripheral
    float tree_scroll_ = 0.0f;
    float regs_scroll_ = 0.0f;
    float fields_scroll_ = 0.0f;
    std::vector<Row> tree_rows_;
    std::vector<Row> reg_rows_;
    ui::Rect tree_area_;
    ui::Rect regs_area_;
    ui::Rect fields_area_;
};

} // namespace ide
