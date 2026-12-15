#pragma once

#include <SDL3/SDL.h>

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "gui/fontbook.hpp"
#include "gui/ui.hpp"
#include "readiness.hpp"

namespace ide {

class ReadinessWindow {
public:
    struct State {
        std::string target_name;
        bool has_project = false;
        std::string project_name;
        std::string project_target;

        bool sdk_required = false;
        bool sdk_ok = true;
        std::string sdk_path;
        std::string sdk_reason;

        std::string compiler_name;
        bool compiler_ok = false;
        std::string compiler_version;
        std::string compiler_dir;
        bool compiler_download = false;

        std::vector<readiness::BackendStatus> backends;

        std::string selected_backend;
        std::string selected_port;
        std::string selected_probe_serial;
        std::size_t programmer_count = 0;
        std::size_t port_count = 0;

        std::vector<std::string> blockers;
    };

    using Action = std::function<void()>;

    bool open(const ui::Palette& palette, const ui::Fonts& fonts);
    void close();
    bool is_open() const { return window_ != nullptr; }
    SDL_Window* window() const { return window_; }
    bool close_requested() const { return close_requested_; }
    void clear_close_request() { close_requested_ = false; }
    void set_palette(const ui::Palette& palette) { ctx_.palette = palette; }

    void set_state(State state) { state_ = std::move(state); }
    void set_on_refresh(Action cb) { on_refresh_ = std::move(cb); }
    void set_on_fetch_sdk(Action cb) { on_fetch_sdk_ = std::move(cb); }
    void set_on_choose_sdk(Action cb) { on_choose_sdk_ = std::move(cb); }
    void set_on_download_toolchain(Action cb) { on_download_toolchain_ = std::move(cb); }
    void set_on_install_tools(Action cb) { on_install_tools_ = std::move(cb); }
    void set_on_scan_probes(Action cb) { on_scan_probes_ = std::move(cb); }
    void set_on_open_monitor(Action cb) { on_open_monitor_ = std::move(cb); }
    void set_on_open_settings(Action cb) { on_open_settings_ = std::move(cb); }

    void handle_event(const SDL_Event& e);
    void frame();
    bool save_screenshot(const std::string& path);

private:
    void draw_header();
    void draw_body();
    void draw_status();

    struct ActionHit {
        ui::Rect rect;
        Action* action = nullptr;
    };

    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    int width_ = 860;
    int height_ = 620;
    bool close_requested_ = false;

    ui::Context ctx_;
    ui::Fonts fonts_;
    State state_;
    std::vector<ActionHit> hits_;

    Action on_refresh_;
    Action on_fetch_sdk_;
    Action on_choose_sdk_;
    Action on_download_toolchain_;
    Action on_install_tools_;
    Action on_scan_probes_;
    Action on_open_monitor_;
    Action on_open_settings_;
};

} // namespace ide
