#pragma once

#include <SDL3/SDL.h>

#include <cstdint>
#include <string>
#include <vector>

#include "gui/fontbook.hpp"
#include "gui/line_edit.hpp"
#include "gui/ui.hpp"
#include "serial_monitor.hpp"

namespace ide {

// A separate window with the log of a serial port and a line to send to the device.
// Closing the window closes the port.
class MonitorWindow {
public:
    bool open(const ui::Palette& palette, const ui::Fonts& fonts);
    void close();
    bool is_open() const { return window_ != nullptr; }
    SDL_Window* window() const { return window_; }
    bool close_requested() const { return close_requested_; }
    void clear_close_request() { close_requested_ = false; }
    void set_palette(const ui::Palette& palette) { ctx_.palette = palette; }

    // Opens the port with the given speed. On failure, status() tells why.
    bool connect(const std::string& port, int baud);
    void disconnect();
    bool connected() const { return port_.is_open(); }
    const std::string& port_name() const { return port_name_; }
    const std::string& status() const { return status_; }
    const serial::Log& log() const { return log_; }
    serial::Log& log() { return log_; }
    // Send a line from the embedded panel (no window/input field required).
    bool send_text(const std::string& text, std::string& error);
    // Drain received data into the log even when the window is not open (for embedded panel).
    void poll();

    // "[ЧЧ:ММ:СС.ммм] " in front of every log line. The app may persist this
    // switch in Settings (key "monitor.timestamps").
    bool timestamps() const { return timestamps_; }
    void set_timestamps(bool on) { timestamps_ = on; }

    // Reopen the port after the device disappeared. The app may persist this
    // switch in Settings (key "monitor.auto_reconnect").
    bool auto_reconnect() const { return auto_reconnect_; }
    void set_auto_reconnect(bool on);
    // True while the window is waiting to retry the port after a loss.
    bool reconnecting() const { return reconnect_pending_; }

    void handle_event(const SDL_Event& e);
    void frame();
    bool save_screenshot(const std::string& path);

private:
    void refresh_ports();
    void send();
    void save_log();
    void open_clicked();
    void handle_loss();
    void maybe_reconnect();
    void history_up();
    void history_down();
    void draw_header();
    void draw_log();
    void draw_input();
    void draw_status();
    void set_clip(const ui::Rect& r);
    void clear_clip();

    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    int width_ = 820;
    int height_ = 520;
    bool close_requested_ = false;

    ui::Context ctx_;
    ui::Fonts fonts_;
    serial::Port port_;
    serial::Log log_;
    ui::LineEdit input_;
    std::vector<std::string> ports_;
    std::uint32_t ports_ms_ = 0; // when the port list was last rescanned
    std::string port_name_;
    int baud_ = 115200;
    std::string status_;
    int scroll_ = 0; // lines above the bottom of the log
    ui::Rect log_rect_;

    // Sent lines, oldest first. history_pos_ == history_.size() means a new line.
    std::vector<std::string> history_;
    std::size_t history_pos_ = 0;
    std::string history_draft_; // the line being typed before browsing the history

    bool timestamps_ = false;
    bool auto_reconnect_ = true;
    bool want_open_ = false;      // the user asked for an open port, so a retry makes sense
    bool reconnect_pending_ = false;
    std::uint64_t next_retry_ms_ = 0; // SDL_GetTicks() of the next open attempt
};

} // namespace ide
