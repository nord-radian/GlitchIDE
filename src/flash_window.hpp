#pragma once

#include <SDL3/SDL.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "gui/fontbook.hpp"
#include "gui/line_edit.hpp"
#include "gui/ui.hpp"
#include "probe.hpp"

namespace ide {

// A separate window with the flash panel and the fuses/option bytes tab.
// It only draws and collects the values; the app builds the flash::Request
// and runs the commands.
class FlashWindow {
public:
    // One image of the flash panel: what is written, where and how big it is.
    struct ImageRow {
        std::string name;    // bootloader, таблица разделов, приложение, NVS, ...
        std::string address; // "0x1000"
        std::string size;    // "24 КБ"
        std::string file;    // empty: a partition without an image
    };

    struct State {
        std::string target_name;
        std::string mcu;
        bool has_project = false;
        bool busy = false;
        bool avr = false;   // AVR fuses
        bool stm32 = false; // STM32 option bytes
        bool esp = false;
        std::vector<ImageRow> images;
        std::vector<probe::Programmer> programmers;
        std::vector<std::string> ports;
        std::string serial;
        std::string port;
        std::string backend;
        int baud = 0;
        bool verify = true;
        bool reset = true;
        bool open_monitor = false;
        std::string status;
    };

    enum class Action {
        Flash,
        Verify,
        Erase,
        EraseAll,
        Read,
        Reset,
        FuseRead,
        FuseWrite,
        OptionRead,
        OptionWrite,
    };

    using Handler = std::function<void(Action)>;
    using Refresh = std::function<void()>;

    bool open(const ui::Palette& palette, const ui::Fonts& fonts);
    void close();
    bool is_open() const { return window_ != nullptr; }
    SDL_Window* window() const { return window_; }
    bool close_requested() const { return close_requested_; }
    void clear_close_request() { close_requested_ = false; }
    void set_palette(const ui::Palette& palette) { ctx_.palette = palette; }

    void set_state(State state);
    void set_handler(Handler handler) { handler_ = std::move(handler); }
    void set_refresh(Refresh refresh) { refresh_ = std::move(refresh); }
    void set_status(const std::string& status) { state_.status = status; }
    void set_busy(bool busy) { state_.busy = busy; }
    void set_fuse(const std::string& memory, std::uint8_t value);
    void set_option_bytes(const std::vector<std::uint8_t>& bytes);

    // Screen rect of tab 0 (flash) or 1 (fuses/option bytes), for clicks and tests.
    ui::Rect tab_rect(int index) const;

    // Widget values, read by the app when an action runs.
    std::string backend() const;
    std::string port() const;
    std::string serial() const;
    std::string programmer() const;
    int baud() const;
    bool verify() const { return verify_; }
    bool reset() const { return reset_; }
    bool open_monitor() const { return open_monitor_; }
    std::string fuse_memory() const;
    std::string fuse_value() const { return fuse_input_.text(); }
    bool option_hardware_watchdog() const { return option_hw_wdg_; }
    bool option_reset_standby() const { return option_rst_standby_; }
    bool option_reset_stop() const { return option_rst_stop_; }
    std::uint8_t option_user() const;

    void handle_event(const SDL_Event& e);
    void frame();
    bool save_screenshot(const std::string& path);

private:
    void emit(Action action);
    void draw_header();
    void draw_flash_tab();
    void draw_fuse_tab();
    void draw_fuse_avr();
    void draw_fuse_stm32();
    void draw_status();
    void draw_field(const ui::Rect& r, const ui::LineEdit& edit, bool focused, const std::string& placeholder);
    void set_clip(const ui::Rect& r);
    void clear_clip();

    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    int width_ = 980;
    int height_ = 660;
    bool close_requested_ = false;

    ui::Context ctx_;
    ui::Fonts fonts_;
    Handler handler_;
    Refresh refresh_;
    State state_;

    int tab_ = 0; // 0: flash, 1: fuses/option bytes
    ui::Rect tab_rects_[2];

    // Flash tab values.
    std::vector<probe::Programmer> programmers_;
    std::vector<std::string> ports_;
    std::vector<std::string> backend_values_;
    int backend_index_ = 0;
    int programmer_index_ = 0;
    int port_index_ = 0;
    std::vector<int> bauds_;
    int baud_index_ = 0;
    bool verify_ = true;
    bool reset_ = true;
    bool open_monitor_ = false;

    // Fuses tab values.
    int fuse_memory_index_ = 0;
    std::uint8_t fuse_values_[4] = {0, 0, 0, 0};
    bool fuse_known_[4] = {false, false, false, false};
    ui::LineEdit fuse_input_;
    bool fuse_focus_ = false;
    ui::Rect fuse_field_;

    // STM32 option bytes.
    std::vector<std::uint8_t> option_bytes_;
    bool option_hw_wdg_ = false;
    bool option_rst_standby_ = false;
    bool option_rst_stop_ = false;
    std::uint8_t option_user_ = 0xFF;
    ui::LineEdit option_input_;
    bool option_focus_ = false;
    ui::Rect option_field_;
};

} // namespace ide
