#include "monitor_window.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>

#include "gui/dialogs.hpp"
#include "probe.hpp"

namespace fs = std::filesystem;

namespace ide {

namespace {

constexpr float kHeaderH = 76.0f;
constexpr float kInputH = 44.0f;
constexpr float kStatusH = 26.0f;
constexpr float kPad = 16.0f;
constexpr float kLineH = 18.0f;
constexpr std::uint32_t kRescanMs = 2000;
constexpr std::uint64_t kRetryMs = 1000;
constexpr int kBauds[] = {9600, 115200, 921600};

std::string timestamp_prefix(serial::TimePoint at) {
    return "[" + serial::format_timestamp(at) + "] ";
}

std::string with_timestamp(const std::string& line, serial::TimePoint at) {
    return timestamp_prefix(at) + line;
}

} // namespace

bool MonitorWindow::open(const ui::Palette& palette, const ui::Fonts& fonts) {
    if (window_) return true;
    window_ = SDL_CreateWindow("Glitch IDE - монитор порта", width_, height_,
                               SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window_) return false;
    SDL_SetWindowMinimumSize(window_, 720, 380);
    renderer_ = SDL_CreateRenderer(window_, nullptr);
    if (!renderer_) {
        SDL_DestroyWindow(window_);
        window_ = nullptr;
        return false;
    }
    SDL_SetRenderVSync(renderer_, 0);
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
    SDL_StartTextInput(window_);
    fonts_ = fonts;
    ctx_.renderer = renderer_;
    ctx_.fonts = &fonts_;
    ctx_.palette = palette;
    close_requested_ = false;
    refresh_ports();
    return true;
}

void MonitorWindow::close() {
    disconnect();
    if (renderer_) SDL_DestroyRenderer(renderer_);
    if (window_) SDL_DestroyWindow(window_);
    renderer_ = nullptr;
    window_ = nullptr;
}

bool MonitorWindow::connect(const std::string& port, int baud) {
    disconnect();
    if (port.empty()) {
        status_ = "порт не выбран";
        return false;
    }
    std::string error;
    if (!port_.open(port, baud, error)) {
        status_ = "не открылся " + port + ": " + error;
        log_.add("== " + status_);
        return false;
    }
    port_name_ = port;
    baud_ = baud;
    status_.clear();
    want_open_ = true;
    reconnect_pending_ = false;
    log_.add("== Открыт " + port + ", " + std::to_string(baud) + " бод, 8N1");
    return true;
}

void MonitorWindow::disconnect() {
    want_open_ = false;
    reconnect_pending_ = false;
    if (!port_.is_open()) {
        status_.clear();
        return;
    }
    port_.close();
    status_.clear();
    log_.add("== Порт закрыт");
}

void MonitorWindow::set_auto_reconnect(bool on) {
    auto_reconnect_ = on;
    if (!on && reconnect_pending_) {
        reconnect_pending_ = false;
        status_ = "автоподключение выключено";
        return;
    }
    // Turning it back on while the device is still gone starts retrying right away.
    if (on && want_open_ && !port_.is_open() && !port_name_.empty()) {
        reconnect_pending_ = true;
        next_retry_ms_ = SDL_GetTicks();
    }
}

void MonitorWindow::refresh_ports() {
    ports_ms_ = SDL_GetTicks();
    ports_ = probe::serial_ports();
    if (port_name_.empty() && !ports_.empty()) port_name_ = ports_.front();
    if (!port_name_.empty() && std::find(ports_.begin(), ports_.end(), port_name_) == ports_.end()) {
        ports_.insert(ports_.begin(), port_name_);
    }
}

void MonitorWindow::handle_event(const SDL_Event& raw) {
    SDL_Event conv = raw;
    switch (conv.type) {
        case SDL_EVENT_MOUSE_MOTION:
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
        case SDL_EVENT_MOUSE_WHEEL:
            if (renderer_) SDL_ConvertEventToRenderCoordinates(renderer_, &conv);
            break;
        default:
            break;
    }
    const SDL_Event& e = conv;
    switch (e.type) {
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            close_requested_ = true;
            break;
        case SDL_EVENT_WINDOW_RESIZED:
            width_ = e.window.data1;
            height_ = e.window.data2;
            break;
        case SDL_EVENT_MOUSE_MOTION:
            ctx_.input.mouse_x = e.motion.x;
            ctx_.input.mouse_y = e.motion.y;
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            if (e.button.button != SDL_BUTTON_LEFT) break;
            ctx_.input.mouse_x = e.button.x;
            ctx_.input.mouse_y = e.button.y;
            ctx_.input.down = true;
            ctx_.input.pressed = true;
            break;
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.button != SDL_BUTTON_LEFT) break;
            ctx_.input.mouse_x = e.button.x;
            ctx_.input.mouse_y = e.button.y;
            ctx_.input.down = false;
            ctx_.input.released = true;
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            ctx_.input.mouse_x = e.wheel.mouse_x;
            ctx_.input.mouse_y = e.wheel.mouse_y;
            if (ui::contains(log_rect_, e.wheel.mouse_x, e.wheel.mouse_y)) {
                scroll_ = std::max(0, scroll_ + (e.wheel.y > 0 ? 3 : e.wheel.y < 0 ? -3 : 0));
            }
            break;
        case SDL_EVENT_TEXT_INPUT:
            input_.insert(e.text.text);
            break;
        case SDL_EVENT_KEY_DOWN:
            if (e.key.key == SDLK_RETURN || e.key.key == SDLK_KP_ENTER) {
                send();
            } else if (e.key.key == SDLK_UP) {
                history_up();
            } else if (e.key.key == SDLK_DOWN) {
                history_down();
            } else {
                input_.key(e.key.key, static_cast<SDL_Keymod>(e.key.mod));
            }
            break;
        default:
            break;
    }
}

void MonitorWindow::history_up() {
    if (history_.empty()) return;
    if (history_pos_ == history_.size()) {
        history_draft_ = input_.text();
        history_pos_ = history_.size() - 1;
    } else if (history_pos_ > 0) {
        --history_pos_;
    }
    input_.set(history_[history_pos_]);
}

void MonitorWindow::history_down() {
    if (history_.empty() || history_pos_ >= history_.size()) return;
    ++history_pos_;
    input_.set(history_pos_ == history_.size() ? history_draft_ : history_[history_pos_]);
}

void MonitorWindow::send() {
    const std::string text = input_.text();
    std::string error;
    if (!port_.write_line(text, error)) {
        status_ = "не отправлено: " + error;
        return;
    }
    log_.add("> " + text);
    if (!text.empty() && (history_.empty() || history_.back() != text)) {
        history_.push_back(text);
    }
    history_pos_ = history_.size();
    history_draft_.clear();
    input_.set("");
    scroll_ = 0;
    status_.clear();
}

void MonitorWindow::open_clicked() {
    if (connected() || reconnect_pending_) {
        disconnect();
        return;
    }
    if (connect(port_name_, baud_)) return;
    want_open_ = true;
    if (auto_reconnect_ && !port_name_.empty()) {
        reconnect_pending_ = true;
        next_retry_ms_ = SDL_GetTicks() + kRetryMs;
    }
}

void MonitorWindow::handle_loss() {
    port_.close();
    status_ = "устройство отключено";
    log_.add("== связь потеряна: " + status_);
    if (auto_reconnect_ && want_open_ && !port_name_.empty()) {
        reconnect_pending_ = true;
        next_retry_ms_ = SDL_GetTicks() + kRetryMs;
    }
}

void MonitorWindow::maybe_reconnect() {
    if (!auto_reconnect_ || !reconnect_pending_) return;
    if (!want_open_ || port_.is_open() || port_name_.empty()) {
        reconnect_pending_ = false;
        return;
    }
    const std::uint64_t now = SDL_GetTicks();
    if (now < next_retry_ms_) return;
    next_retry_ms_ = now + kRetryMs;
    std::string error;
    if (port_.open(port_name_, baud_, error)) {
        reconnect_pending_ = false;
        status_.clear();
        log_.add("== Связь восстановлена: " + port_name_ + ", " + std::to_string(baud_) + " бод, 8N1");
    } else {
        status_ = "переподключение: " + error;
    }
}

void MonitorWindow::save_log() {
    const std::string path = dialogs::save_export("serial-monitor.log", "*.log;*.txt",
                                                  "Лог (*.log, *.txt)");
    if (path.empty()) return;
    std::ofstream out(fs::u8path(path), std::ios::binary | std::ios::trunc);
    if (!out) {
        status_ = "не удалось сохранить лог: " + path;
        return;
    }
    const auto& lines = log_.lines();
    const auto& times = log_.times();
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (timestamps_ && i < times.size()) {
            out << with_timestamp(lines[i], times[i]);
        } else {
            out << lines[i];
        }
        out << '\n';
    }
    out.flush();
    if (!out.good()) {
        status_ = "ошибка записи лога: " + path;
        return;
    }
    status_ = "лог сохранён: " + path;
}

bool MonitorWindow::save_screenshot(const std::string& path) {
    if (!renderer_) return false;
    SDL_Surface* pixels = SDL_RenderReadPixels(renderer_, nullptr);
    if (!pixels) return false;
    const bool ok = SDL_SaveBMP(pixels, path.c_str());
    SDL_DestroySurface(pixels);
    return ok;
}

bool MonitorWindow::send_text(const std::string& text, std::string& error) {
    if (!port_.is_open()) {
        error = "порт не открыт";
        return false;
    }
    log_.add("> " + text);
    if (!port_.write_line(text, error)) {
        log_.add("== Ошибка отправки: " + error);
        status_ = "ошибка отправки";
        return false;
    }
    if (!history_.empty() && history_.back() == text) {
        // keep history compact
    } else if (!text.empty()) {
        history_.push_back(text);
    }
    history_pos_ = history_.size();
    return true;
}

void MonitorWindow::poll() {
    if (port_.is_open() && port_.lost()) handle_loss();
    maybe_reconnect();
    for (serial::ReceivedLine& line : port_.take_received()) {
        log_.add(std::move(line.text), line.at);
    }
}

void MonitorWindow::frame() {
    if (!window_) return;
    SDL_GetRenderOutputSize(renderer_, &width_, &height_);
    if (SDL_GetTicks() - ports_ms_ >= kRescanMs) refresh_ports();
    SDL_SetRenderDrawColor(renderer_, ctx_.palette.window_bg.r, ctx_.palette.window_bg.g,
                           ctx_.palette.window_bg.b, 255);
    SDL_RenderClear(renderer_);
    ui::begin_frame(ctx_);
    draw_header();
    draw_log();
    draw_input();
    draw_status();
    ui::end_frame(ctx_);
    SDL_RenderPresent(renderer_);
    ctx_.input.pressed = false;
    ctx_.input.released = false;
}

void MonitorWindow::draw_header() {
    const float w = static_cast<float>(width_);
    ui::fill_rect(ctx_, ui::Rect{0, 0, w, kHeaderH}, ctx_.palette.panel_bg);
    ui::separator(ctx_, ui::Rect{0, kHeaderH - 1.0f, w, 1.0f});

    const float row1_y = 9.0f;
    const float row1_h = 28.0f;
    const float label_y = row1_y + (row1_h - ui::text_height(fonts_.regular)) / 2.0f;

    float x = kPad;
    ui::draw_text(ctx_, fonts_.regular, "Порт", x, label_y, ctx_.palette.text_dim);
    x += ui::text_width(fonts_.regular, "Порт") + 6.0f;
    const ui::Rect port_r{x, row1_y, 170.0f, row1_h};

    std::vector<std::string> items = ports_;
    int current = 0;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (items[i] == port_name_) current = static_cast<int>(i);
    }
    const int port_pick = ui::dropdown(ctx_, "mon_port", port_r, items, current);
    if (port_pick >= 0 && !connected()) port_name_ = items[port_pick];

    x = port_r.x + port_r.w + 12.0f;
    ui::draw_text(ctx_, fonts_.regular, "Скорость, бод", x, label_y, ctx_.palette.text_dim);
    x += ui::text_width(fonts_.regular, "Скорость, бод") + 6.0f;
    const ui::Rect baud_r{x, row1_y, 96.0f, row1_h};

    std::vector<std::string> bauds;
    int baud_current = 0;
    for (std::size_t i = 0; i < std::size(kBauds); ++i) {
        bauds.push_back(std::to_string(kBauds[i]));
        if (kBauds[i] == baud_) baud_current = static_cast<int>(i);
    }
    const int baud_pick = ui::dropdown(ctx_, "mon_baud", baud_r, bauds, baud_current);
    if (baud_pick >= 0 && !connected()) baud_ = kBauds[baud_pick];

    x = baud_r.x + baud_r.w + 12.0f;
    const char* open_label = connected() ? "Закрыть" : reconnect_pending_ ? "Отмена" : "Открыть";
    if (ui::button(ctx_, "mon_open", ui::Rect{x, row1_y, 104.0f, row1_h}, open_label)) {
        open_clicked();
    }
    if (ui::button(ctx_, "mon_clear", ui::Rect{w - kPad - 96.0f, row1_y, 96.0f, row1_h}, "Очистить")) {
        log_.clear();
        scroll_ = 0;
    }

    const float row2_y = row1_y + row1_h + 7.0f;
    const float row2_h = 26.0f;
    float bx = kPad;
    if (ui::toggle_button(ctx_, "mon_time", ui::Rect{bx, row2_y, 150.0f, row2_h},
                          "Метки времени", timestamps_)) {
        timestamps_ = !timestamps_;
    }
    bx += 158.0f;
    if (ui::toggle_button(ctx_, "mon_reconnect", ui::Rect{bx, row2_y, 190.0f, row2_h},
                          "Автоподключение", auto_reconnect_)) {
        set_auto_reconnect(!auto_reconnect_);
    }
    bx += 198.0f;
    if (ui::button(ctx_, "mon_save", ui::Rect{bx, row2_y, 170.0f, row2_h}, "Сохранить лог…")) {
        save_log();
    }
}

void MonitorWindow::set_clip(const ui::Rect& r) {
    SDL_Rect c{static_cast<int>(r.x), static_cast<int>(r.y), static_cast<int>(r.w), static_cast<int>(r.h)};
    SDL_SetRenderClipRect(renderer_, &c);
}

void MonitorWindow::clear_clip() {
    SDL_SetRenderClipRect(renderer_, nullptr);
}

void MonitorWindow::draw_log() {
    const float w = static_cast<float>(width_);
    log_rect_ = ui::Rect{0, kHeaderH, w, static_cast<float>(height_) - kHeaderH - kInputH - kStatusH};
    const int visible = std::max(1, static_cast<int>((log_rect_.h - 8.0f) / kLineH));
    const int total = static_cast<int>(log_.size());
    scroll_ = std::clamp(scroll_, 0, std::max(0, total - visible));

    set_clip(log_rect_);
    const int end = total - scroll_;
    const int start = std::max(0, end - visible);
    const auto& lines = log_.lines();
    const auto& times = log_.times();
    float y = log_rect_.y + 4.0f;
    for (int i = start; i < end; ++i) {
        const std::string& line = lines[static_cast<std::size_t>(i)];
        SDL_Color color = ctx_.palette.text;
        if (line.rfind("> ", 0) == 0) color = ctx_.palette.accent;
        else if (line.rfind("== ", 0) == 0) color = ctx_.palette.text_dim;
        float x = kPad;
        if (timestamps_ && static_cast<std::size_t>(i) < times.size()) {
            const std::string prefix = timestamp_prefix(times[static_cast<std::size_t>(i)]);
            ui::draw_text(ctx_, fonts_.mono, prefix, x, y, ctx_.palette.text_dim);
            x += ui::text_width(fonts_.mono, prefix);
        }
        ui::draw_text(ctx_, fonts_.mono, line, x, y, color);
        y += kLineH;
    }
    clear_clip();
}

void MonitorWindow::draw_input() {
    const float w = static_cast<float>(width_);
    const float y = static_cast<float>(height_) - kStatusH - kInputH;
    const ui::Rect field{kPad, y + 8.0f, w - 2 * kPad - 120.0f, 28.0f};
    ui::fill_rect(ctx_, field, ctx_.palette.button_bg);
    ui::stroke_rect(ctx_, field, ctx_.palette.accent);

    set_clip(field);
    const float ty = field.y + (field.h - ui::text_height(fonts_.mono)) / 2.0f;
    const std::string text = input_.text();
    if (text.empty()) {
        ui::draw_text(ctx_, fonts_.mono, "строка для отправки, Enter", field.x + 8.0f, ty, ctx_.palette.text_dim);
    } else {
        ui::draw_text(ctx_, fonts_.mono, text, field.x + 8.0f, ty, ctx_.palette.text);
    }
    const int col = std::clamp(input_.buffer().caret().col, 0, static_cast<int>(text.size()));
    const float cx = field.x + 8.0f + ui::text_width(fonts_.mono, text.substr(0, col));
    ui::fill_rect(ctx_, ui::Rect{cx, field.y + 6.0f, 1.0f, field.h - 12.0f}, ctx_.palette.text);
    clear_clip();

    if (ui::button(ctx_, "mon_send", ui::Rect{w - kPad - 100.0f, y + 8.0f, 100.0f, 28.0f}, "Отправить")) {
        send();
    }
}

void MonitorWindow::draw_status() {
    const float w = static_cast<float>(width_);
    const float y = static_cast<float>(height_) - kStatusH;
    ui::fill_rect(ctx_, ui::Rect{0, y, w, kStatusH}, ctx_.palette.panel_bg);
    std::string text;
    if (reconnect_pending_) {
        text = "Переподключение… " + port_name_ + ", " + std::to_string(baud_) + " бод";
    } else if (connected()) {
        text = "Открыт: " + port_name_ + ", " + std::to_string(baud_) + " бод, 8N1";
    } else {
        text = "Порт закрыт";
    }
    if (!status_.empty()) text += "   " + status_;
    ui::draw_text(ctx_, fonts_.regular, text, kPad, y + 5.0f, ctx_.palette.text_dim);
}

} // namespace ide
