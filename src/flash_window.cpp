#include "flash_window.hpp"

#include <algorithm>
#include <cstdio>

#include "flash.hpp"

namespace ide {

namespace {

constexpr float kHeaderH = 52.0f;
constexpr float kTabsH = 38.0f;
constexpr float kStatusH = 26.0f;
constexpr float kPad = 16.0f;
constexpr float kRowH = 22.0f;
constexpr float kFieldH = 28.0f;

std::vector<std::string> backend_labels() {
    return {"автоматически", "openocd", "jlink", "avrdude", "ESP32 (встроенный)", "esptool", "dfu"};
}

std::vector<std::string> backend_values() {
    return {"", "openocd", "jlink", "avrdude", "esp", "esptool", "dfu"};
}

std::vector<std::string> baud_labels(const int baud) {
    std::vector<std::string> out;
    out.push_back("скорость цели");
    for (const int v : {9600, 57600, 115200, 230400, 460800, 921600}) out.push_back(std::to_string(v));
    if (baud > 0 && baud != 9600 && baud != 57600 && baud != 115200 && baud != 230400 && baud != 460800 &&
        baud != 921600) {
        out.push_back(std::to_string(baud));
    }
    return out;
}

std::vector<int> baud_values(const int baud) {
    std::vector<int> out{0, 9600, 57600, 115200, 230400, 460800, 921600};
    if (baud > 0 && std::find(out.begin(), out.end(), baud) == out.end()) out.push_back(baud);
    return out;
}

int index_of(const std::vector<std::string>& items, const std::string& value) {
    const auto it = std::find(items.begin(), items.end(), value);
    return it == items.end() ? -1 : static_cast<int>(it - items.begin());
}

} // namespace

bool FlashWindow::open(const ui::Palette& palette, const ui::Fonts& fonts) {
    if (window_) return true;
    window_ = SDL_CreateWindow("Glitch IDE - прошивка", width_, height_,
                               SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window_) return false;
    SDL_SetWindowMinimumSize(window_, 760, 480);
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
    return true;
}

void FlashWindow::close() {
    if (renderer_) SDL_DestroyRenderer(renderer_);
    if (window_) SDL_DestroyWindow(window_);
    renderer_ = nullptr;
    window_ = nullptr;
}

void FlashWindow::set_state(State state) {
    const std::string status = state_.status;
    const std::string old_target = state_.target_name;
    state_ = std::move(state);
    if (state_.status.empty()) state_.status = status;
    if (!state_.target_name.empty() && state_.target_name != old_target) {
        for (bool& known : fuse_known_) known = false;
        option_bytes_.clear();
    }
    programmers_ = state_.programmers;
    ports_ = state_.ports;
    if (!state_.port.empty() && std::find(ports_.begin(), ports_.end(), state_.port) == ports_.end()) {
        ports_.insert(ports_.begin(), state_.port);
    }
    backend_values_ = backend_values();
    backend_index_ = std::max(0, index_of(backend_values_, state_.backend));

    port_index_ = std::max(0, index_of(ports_, state_.port));
    programmer_index_ = 0;
    for (std::size_t i = 0; i < programmers_.size(); ++i) {
        const probe::Programmer& p = programmers_[i];
        if (!state_.serial.empty() && p.serial == state_.serial) {
            programmer_index_ = static_cast<int>(i);
            break;
        }
        if (!state_.port.empty() && p.port == state_.port) programmer_index_ = static_cast<int>(i);
    }

    const std::vector<int> bauds = baud_values(state_.baud);
    bauds_ = bauds;
    baud_index_ = std::max(0, static_cast<int>(std::find(bauds_.begin(), bauds_.end(), state_.baud) - bauds_.begin()));
    verify_ = state_.verify;
    reset_ = state_.reset;
    open_monitor_ = state_.open_monitor;
}

void FlashWindow::set_fuse(const std::string& memory, std::uint8_t value) {
    const std::vector<std::string>& memories = flash::avr_fuse_memories();
    const auto it = std::find(memories.begin(), memories.end(), memory);
    if (it == memories.end()) return;
    const std::size_t index = static_cast<std::size_t>(it - memories.begin());
    fuse_values_[index] = value;
    fuse_known_[index] = true;
}

void FlashWindow::set_option_bytes(const std::vector<std::uint8_t>& bytes) {
    option_bytes_ = bytes;
    if (bytes.size() >= 4) {
        option_user_ = bytes[2];
        option_hw_wdg_ = ((bytes[2] >> 5) & 1) == 0;
        option_rst_standby_ = ((bytes[2] >> 6) & 1) == 0;
        option_rst_stop_ = ((bytes[2] >> 7) & 1) == 0;
        char hex[8];
        std::snprintf(hex, sizeof hex, "0x%02x", option_user_);
        option_input_.set(hex);
    }
}

std::string FlashWindow::backend() const {
    if (backend_index_ < 0 || backend_index_ >= static_cast<int>(backend_values_.size())) return {};
    return backend_values_[static_cast<std::size_t>(backend_index_)];
}

std::string FlashWindow::port() const {
    if (ports_.empty()) return state_.port;
    if (port_index_ < 0 || port_index_ >= static_cast<int>(ports_.size())) return {};
    return ports_[static_cast<std::size_t>(port_index_)];
}

std::string FlashWindow::serial() const {
    if (programmers_.empty() || programmer_index_ < 0 || programmer_index_ >= static_cast<int>(programmers_.size())) {
        return state_.serial;
    }
    return programmers_[static_cast<std::size_t>(programmer_index_)].serial;
}

std::string FlashWindow::programmer() const {
    if (programmers_.empty() || programmer_index_ < 0 || programmer_index_ >= static_cast<int>(programmers_.size())) {
        return {};
    }
    return programmers_[static_cast<std::size_t>(programmer_index_)].name;
}

int FlashWindow::baud() const {
    if (bauds_.empty() || baud_index_ < 0 || baud_index_ >= static_cast<int>(bauds_.size())) return state_.baud;
    return bauds_[static_cast<std::size_t>(baud_index_)];
}

std::uint8_t FlashWindow::option_user() const {
    std::uint8_t value = 0;
    if (flash::parse_fuse_hex(option_input_.text(), value)) return value;
    return option_user_;
}

std::string FlashWindow::fuse_memory() const {
    const std::vector<std::string>& memories = flash::avr_fuse_memories();
    if (fuse_memory_index_ < 0 || fuse_memory_index_ >= static_cast<int>(memories.size())) return {};
    return memories[static_cast<std::size_t>(fuse_memory_index_)];
}

ui::Rect FlashWindow::tab_rect(int index) const {
    if (index < 0 || index > 1) return {};
    return tab_rects_[index];
}

void FlashWindow::emit(Action action) {
    if (handler_) handler_(action);
}

void FlashWindow::handle_event(const SDL_Event& raw) {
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
        case SDL_EVENT_TEXT_INPUT:
            if (fuse_focus_) fuse_input_.insert(e.text.text);
            if (option_focus_) option_input_.insert(e.text.text);
            break;
        case SDL_EVENT_KEY_DOWN: {
            const SDL_Keymod mod = static_cast<SDL_Keymod>(e.key.mod);
            if (e.key.key == SDLK_ESCAPE) {
                if (fuse_focus_ || option_focus_) {
                    fuse_focus_ = false;
                    option_focus_ = false;
                } else {
                    close_requested_ = true;
                }
                break;
            }
            if (fuse_focus_ && fuse_input_.key(e.key.key, mod)) break;
            if (option_focus_ && option_input_.key(e.key.key, mod)) break;
            break;
        }
        default:
            break;
    }
}

bool FlashWindow::save_screenshot(const std::string& path) {
    if (!renderer_) return false;
    SDL_Surface* pixels = SDL_RenderReadPixels(renderer_, nullptr);
    if (!pixels) return false;
    const bool ok = SDL_SaveBMP(pixels, path.c_str());
    SDL_DestroySurface(pixels);
    return ok;
}

void FlashWindow::frame() {
    if (!window_) return;
    SDL_GetRenderOutputSize(renderer_, &width_, &height_);
    ctx_.screen_h = static_cast<float>(height_);
    SDL_SetRenderDrawColor(renderer_, ctx_.palette.window_bg.r, ctx_.palette.window_bg.g,
                           ctx_.palette.window_bg.b, 255);
    SDL_RenderClear(renderer_);
    ui::begin_frame(ctx_);
    draw_header();
    if (tab_ == 0) draw_flash_tab();
    else draw_fuse_tab();
    draw_status();
    ui::end_frame(ctx_);
    SDL_RenderPresent(renderer_);
    ctx_.input.pressed = false;
    ctx_.input.released = false;
}

void FlashWindow::set_clip(const ui::Rect& r) {
    SDL_Rect c{static_cast<int>(r.x), static_cast<int>(r.y), static_cast<int>(r.w), static_cast<int>(r.h)};
    SDL_SetRenderClipRect(renderer_, &c);
}

void FlashWindow::clear_clip() {
    SDL_SetRenderClipRect(renderer_, nullptr);
}

void FlashWindow::draw_header() {
    const float w = static_cast<float>(width_);
    ui::fill_rect(ctx_, ui::Rect{0, 0, w, kHeaderH}, ctx_.palette.panel_bg);
    std::string title = "Прошивка";
    if (!state_.target_name.empty()) title += " - " + state_.target_name;
    if (!state_.mcu.empty()) title += " (" + state_.mcu + ")";
    ui::draw_text(ctx_, fonts_.bold, title, kPad, 16.0f, ctx_.palette.text);
    if (state_.busy) {
        ui::draw_text(ctx_, fonts_.regular, "идут операции...", w - kPad - 160.0f, 18.0f, ctx_.palette.accent);
    }

    const ui::Rect flash_tab{kPad, kHeaderH, 140.0f, 30.0f};
    const ui::Rect fuse_tab{kPad + 148.0f, kHeaderH, 200.0f, 30.0f};
    tab_rects_[0] = flash_tab;
    tab_rects_[1] = fuse_tab;
    if (ui::tab_button(ctx_, "flash_tab_flash", flash_tab, "Прошивка", tab_ == 0, true)) tab_ = 0;
    if (ui::tab_button(ctx_, "flash_tab_fuse", fuse_tab, "Fuses / option bytes", tab_ == 1, true)) tab_ = 1;
}

void FlashWindow::draw_flash_tab() {
    const float w = static_cast<float>(width_);
    const float bottom = static_cast<float>(height_) - kStatusH;
    float y = kHeaderH + kTabsH + 8.0f;
    const float x = kPad;

    if (!state_.has_project) {
        ui::draw_text(ctx_, fonts_.regular, "Проект не открыт: откройте проект, чтобы прошить его сборку.",
                      x, y, ctx_.palette.text_dim);
        return;
    }

    ui::draw_text(ctx_, fonts_.bold, "Что заливается", x, y, ctx_.palette.text_dim);
    y += kRowH + 4.0f;
    if (state_.images.empty()) {
        ui::draw_text(ctx_, fonts_.regular, "образов нет: соберите проект", x, y, ctx_.palette.text_dim);
        y += kRowH;
    }
    const float row_w = w - 2 * kPad;
    const int max_rows = std::max(1, static_cast<int>((bottom - y - 230.0f) / kRowH));
    for (std::size_t i = 0; i < state_.images.size() && static_cast<int>(i) < max_rows; ++i) {
        const ImageRow& row = state_.images[i];
        ui::fill_rect(ctx_, ui::Rect{x, y - 2.0f, row_w, kRowH - 2.0f}, ctx_.palette.panel_bg);
        ui::draw_text(ctx_, fonts_.regular, row.name, x + 8.0f, y, ctx_.palette.text);
        ui::draw_text(ctx_, fonts_.mono, row.address, x + row_w * 0.36f, y, ctx_.palette.text);
        ui::draw_text(ctx_, fonts_.mono, row.size, x + row_w * 0.52f, y, ctx_.palette.text);
        const std::string file = row.file.empty() ? "раздел без образа" : row.file;
        set_clip(ui::Rect{x + row_w * 0.64f, y - 2.0f, row_w * 0.36f - 8.0f, kRowH});
        ui::draw_text(ctx_, fonts_.mono, file, x + row_w * 0.64f, y,
                      row.file.empty() ? ctx_.palette.text_dim : ctx_.palette.text_dim);
        clear_clip();
        y += kRowH;
    }
    if (static_cast<int>(state_.images.size()) > max_rows) {
        ui::draw_text(ctx_, fonts_.regular,
                      "+ ещё " + std::to_string(state_.images.size() - static_cast<std::size_t>(max_rows)) +
                          " (увеличьте окно)",
                      x, y, ctx_.palette.text_dim);
        y += kRowH;
    }
    y += 8.0f;

    // Backend, port and speed.
    ui::draw_text(ctx_, fonts_.regular, "Бэкенд", x, y + 6.0f, ctx_.palette.text_dim);
    const ui::Rect backend_r{x + 70.0f, y, 190.0f, kFieldH};
    const int picked_backend = ui::dropdown(ctx_, "flash_backend", backend_r, backend_labels(), backend_index_);
    if (picked_backend >= 0) backend_index_ = picked_backend;

    ui::draw_text(ctx_, fonts_.regular, "Порт", backend_r.x + backend_r.w + 12.0f, y + 6.0f, ctx_.palette.text_dim);
    const ui::Rect port_r{backend_r.x + backend_r.w + 56.0f, y, 200.0f, kFieldH};
    std::vector<std::string> port_items = ports_;
    if (port_items.empty()) port_items.push_back("портов нет");
    const int picked_port = ui::dropdown(ctx_, "flash_port", port_r, port_items, port_index_);
    if (picked_port >= 0 && !ports_.empty()) port_index_ = picked_port;

    ui::draw_text(ctx_, fonts_.regular, "Скорость", port_r.x + port_r.w + 12.0f, y + 6.0f, ctx_.palette.text_dim);
    const ui::Rect baud_r{port_r.x + port_r.w + 68.0f, y, 140.0f, kFieldH};
    const int picked_baud = ui::dropdown(ctx_, "flash_baud", baud_r, baud_labels(baud()), baud_index_);
    if (picked_baud >= 0) baud_index_ = picked_baud;
    y += kFieldH + 10.0f;

    // USB programmer with its serial number.
    ui::draw_text(ctx_, fonts_.regular, "Программатор", x, y + 6.0f, ctx_.palette.text_dim);
    const ui::Rect prog_r{x + 100.0f, y, 360.0f, kFieldH};
    std::vector<std::string> prog_items{"не выбран (первый найденный)"};
    for (const probe::Programmer& p : programmers_) {
        std::string label = p.name;
        if (!p.serial.empty()) label += "  [" + p.serial + "]";
        if (!p.port.empty()) label += "  " + p.port;
        prog_items.push_back(label);
    }
    const int picked_prog = ui::dropdown(
        ctx_, "flash_prog", prog_r, prog_items,
        programmer_index_ >= 0 && programmer_index_ < static_cast<int>(programmers_.size()) ? programmer_index_ + 1 : 0);
    if (picked_prog >= 0) {
        programmer_index_ = picked_prog - 1;
        if (programmer_index_ >= 0 && programmer_index_ < static_cast<int>(programmers_.size())) {
            const probe::Programmer& p = programmers_[static_cast<std::size_t>(programmer_index_)];
            if (!p.port.empty()) {
                const auto it = std::find(ports_.begin(), ports_.end(), p.port);
                if (it == ports_.end()) ports_.insert(ports_.begin(), p.port);
                port_index_ = static_cast<int>(std::find(ports_.begin(), ports_.end(), p.port) - ports_.begin());
            }
        }
    }
    if (ui::button(ctx_, "flash_refresh_probes", ui::Rect{prog_r.x + prog_r.w + 10.0f, y, 150.0f, kFieldH},
                   "Обновить список") &&
        refresh_) {
        refresh_();
    }
    y += kFieldH + 10.0f;

    // Checkboxes: verify, reset, open monitor.
    auto checkbox = [&](const char* label, bool& value, float& cx, const float cy) {
        const ui::Rect box{cx, cy + 4.0f, 18.0f, 18.0f};
        ui::fill_rect(ctx_, box, ctx_.palette.button_bg);
        ui::stroke_rect(ctx_, box, ctx_.palette.panel_border);
        if (value) ui::fill_rect(ctx_, ui::Rect{box.x + 4.0f, box.y + 4.0f, 10.0f, 10.0f}, ctx_.palette.accent);
        ui::draw_text(ctx_, fonts_.regular, label, cx + 26.0f, cy + 4.0f, ctx_.palette.text);
        const ui::Rect hit{cx, cy, 32.0f + ui::text_width(fonts_.regular, label), 26.0f};
        if (ctx_.input.pressed && ui::contains(hit, ctx_.input.mouse_x, ctx_.input.mouse_y)) value = !value;
        cx = hit.x + hit.w + 18.0f;
    };
    float cx = x;
    checkbox("Проверять после записи (verify)", verify_, cx, y);
    checkbox("Сброс и запуск после прошивки", reset_, cx, y);
    checkbox("Открыть монитор после прошивки", open_monitor_, cx, y);
    y += 34.0f;

    // Mode buttons.
    const float bw = 128.0f;
    const float gap = 8.0f;
    const bool enabled = !state_.busy;
    if (ui::button(ctx_, "flash_go", ui::Rect{x, y, bw, 32.0f}, "Прошить", enabled)) emit(Action::Flash);
    if (ui::button(ctx_, "flash_verify", ui::Rect{x + (bw + gap), y, bw, 32.0f}, "Проверить", enabled)) emit(Action::Verify);
    if (ui::button(ctx_, "flash_erase", ui::Rect{x + 2 * (bw + gap), y, bw, 32.0f}, "Стереть", enabled)) emit(Action::Erase);
    if (ui::button(ctx_, "flash_erase_all", ui::Rect{x + 3 * (bw + gap), y, bw, 32.0f}, "Стереть всё", enabled)) emit(Action::EraseAll);
    if (ui::button(ctx_, "flash_read", ui::Rect{x + 4 * (bw + gap), y, bw, 32.0f}, "Прочитать обратно", enabled)) emit(Action::Read);
    if (ui::button(ctx_, "flash_reset", ui::Rect{x + 5 * (bw + gap), y, bw, 32.0f}, "Сбросить", enabled)) emit(Action::Reset);
}

void FlashWindow::draw_field(const ui::Rect& r, const ui::LineEdit& edit, bool focused, const std::string& placeholder) {
    ui::fill_rect(ctx_, r, ctx_.palette.button_bg);
    ui::stroke_rect(ctx_, r, focused ? ctx_.palette.accent : ctx_.palette.panel_border);
    set_clip(r);
    const float ty = r.y + (r.h - ui::text_height(fonts_.mono)) / 2.0f;
    const std::string text = edit.text();
    if (text.empty() && !focused) {
        ui::draw_text(ctx_, fonts_.mono, placeholder, r.x + 8.0f, ty, ctx_.palette.text_dim);
    } else {
        ui::draw_text(ctx_, fonts_.mono, text, r.x + 8.0f, ty, ctx_.palette.text);
    }
    if (focused && (SDL_GetTicks() / 500) % 2 == 0) {
        const int col = std::clamp(edit.buffer().caret().col, 0, static_cast<int>(text.size()));
        const float cx = r.x + 8.0f + ui::text_width(fonts_.mono, text.substr(0, col));
        ui::fill_rect(ctx_, ui::Rect{cx, r.y + 5.0f, 1.5f, r.h - 10.0f}, ctx_.palette.text);
    }
    clear_clip();
}

void FlashWindow::draw_fuse_tab() {
    if (state_.avr) {
        draw_fuse_avr();
    } else if (state_.stm32) {
        draw_fuse_stm32();
    } else {
        ui::draw_text(ctx_, fonts_.regular,
                      "Fuses/option bytes есть только у AVR (avrdude) и STM32 (OpenOCD).",
                      kPad, kHeaderH + kTabsH + 16.0f, ctx_.palette.text_dim);
    }
}

void FlashWindow::draw_fuse_avr() {
    const float w = static_cast<float>(width_);
    const std::vector<std::string>& memories = flash::avr_fuse_memories();
    float x = kPad;
    float y = kHeaderH + kTabsH + 8.0f;
    for (std::size_t i = 0; i < memories.size(); ++i) {
        const bool active = static_cast<int>(i) == fuse_memory_index_;
        const ui::Rect r{x, y, 96.0f, 30.0f};
        if (ui::tab_button(ctx_, ("fuse_mem_" + std::to_string(i)).c_str(), r, memories[i].c_str(), active, true)) {
            fuse_memory_index_ = static_cast<int>(i);
        }
        x += 104.0f;
    }
    y += 40.0f;

    const std::string memory = fuse_memory();
    const std::size_t index = static_cast<std::size_t>(std::max(0, fuse_memory_index_));
    ui::draw_text(ctx_, fonts_.bold, memory + " - " + flash::avr_fuse_title(memory), kPad, y, ctx_.palette.text);
    y += 26.0f;
    if (index < 4 && fuse_known_[index]) {
        const std::uint8_t value = fuse_values_[index];
        char hex[8];
        std::snprintf(hex, sizeof hex, "0x%02x", value);
        ui::draw_text(ctx_, fonts_.mono, hex, kPad, y, ctx_.palette.accent);
        y += 24.0f;
        const std::string bits = flash::avr_fuse_bits(state_.mcu, memory, value);
        set_clip(ui::Rect{0, y, w, static_cast<float>(height_) - y - kStatusH - 90.0f});
        std::size_t start = 0;
        while (start <= bits.size() && !bits.empty()) {
            const std::size_t end = bits.find('\n', start);
            const std::string line = bits.substr(start, end == std::string::npos ? std::string::npos : end - start);
            ui::draw_text(ctx_, fonts_.mono, line, kPad, y, ctx_.palette.text_dim);
            y += 20.0f;
            if (y > static_cast<float>(height_) - kStatusH - 100.0f) break;
            if (end == std::string::npos) break;
            start = end + 1;
        }
        clear_clip();
    } else {
        ui::draw_text(ctx_, fonts_.mono, "не прочитано", kPad, y, ctx_.palette.text_dim);
        y += 24.0f;
    }

    const float bottom = static_cast<float>(height_) - kStatusH;
    y = std::max(y + 8.0f, bottom - 86.0f);
    ui::draw_text(ctx_, fonts_.regular,
                  "Запись fuses необратима без программатора высокого напряжения: проверьте значение.",
                  kPad, y, ctx_.palette.text_dim);
    y += 24.0f;
    ui::draw_text(ctx_, fonts_.regular, "Новое значение", kPad, y + 6.0f, ctx_.palette.text_dim);
    fuse_field_ = ui::Rect{kPad + 110.0f, y, 160.0f, kFieldH};
    if (ctx_.input.pressed && ui::contains(fuse_field_, ctx_.input.mouse_x, ctx_.input.mouse_y)) fuse_focus_ = true;
    if (ctx_.input.pressed && !ui::contains(fuse_field_, ctx_.input.mouse_x, ctx_.input.mouse_y)) fuse_focus_ = false;
    draw_field(fuse_field_, fuse_input_, fuse_focus_, "0x00..0xff");
    if (ui::button(ctx_, "fuse_read", ui::Rect{fuse_field_.x + fuse_field_.w + 10.0f, y, 120.0f, kFieldH},
                   "Прочитать", !state_.busy)) {
        emit(Action::FuseRead);
    }
    if (ui::button(ctx_, "fuse_write", ui::Rect{fuse_field_.x + fuse_field_.w + 140.0f, y, 120.0f, kFieldH},
                   "Записать", !state_.busy)) {
        emit(Action::FuseWrite);
    }
}

void FlashWindow::draw_fuse_stm32() {
    const float w = static_cast<float>(width_);
    float y = kHeaderH + kTabsH + 8.0f;
    ui::draw_text(ctx_, fonts_.bold, "Option bytes STM32F1 по адресу 0x1FFFF800", kPad, y, ctx_.palette.text);
    y += 28.0f;
    if (ui::button(ctx_, "opt_read", ui::Rect{kPad, y, 180.0f, kFieldH}, "Прочитать option bytes", !state_.busy)) {
        emit(Action::OptionRead);
    }
    y += kFieldH + 10.0f;

    if (option_bytes_.empty()) {
        ui::draw_text(ctx_, fonts_.mono, "не прочитано", kPad, y, ctx_.palette.text_dim);
        y += 22.0f;
    } else {
        std::string hex;
        char buf[8];
        for (std::size_t i = 0; i < option_bytes_.size(); ++i) {
            std::snprintf(buf, sizeof buf, "%02x ", option_bytes_[i]);
            hex += buf;
            if (i % 8 == 7) hex += "\n";
        }
        std::size_t start = 0;
        while (start <= hex.size() && !hex.empty()) {
            const std::size_t end = hex.find('\n', start);
            ui::draw_text(ctx_, fonts_.mono,
                          hex.substr(start, end == std::string::npos ? std::string::npos : end - start),
                          kPad, y, ctx_.palette.text_dim);
            y += 18.0f;
            if (end == std::string::npos) break;
            start = end + 1;
        }
        y += 4.0f;
        const std::string decoded = flash::stm32_option_text(option_bytes_);
        std::size_t dstart = 0;
        while (dstart <= decoded.size() && !decoded.empty()) {
            const std::size_t end = decoded.find('\n', dstart);
            const std::string line = decoded.substr(dstart, end == std::string::npos ? std::string::npos : end - dstart);
            ui::draw_text(ctx_, fonts_.mono, line, kPad, y, ctx_.palette.text);
            y += 18.0f;
            if (y > static_cast<float>(height_) - kStatusH - 120.0f) break;
            if (end == std::string::npos) break;
            dstart = end + 1;
        }
    }

    const float bottom = static_cast<float>(height_) - kStatusH;
    y = std::max(y + 8.0f, bottom - 130.0f);
    ui::draw_text(ctx_, fonts_.regular,
                  "Запись option bytes может навсегда изменить защиту чипа. Проверьте значения.",
                  kPad, y, ctx_.palette.text_dim);
    y += 24.0f;
    auto checkbox = [&](const char* label, bool& value, float cx, const float cy) {
        const ui::Rect box{cx, cy + 4.0f, 18.0f, 18.0f};
        ui::fill_rect(ctx_, box, ctx_.palette.button_bg);
        ui::stroke_rect(ctx_, box, ctx_.palette.panel_border);
        if (value) ui::fill_rect(ctx_, ui::Rect{box.x + 4.0f, box.y + 4.0f, 10.0f, 10.0f}, ctx_.palette.accent);
        ui::draw_text(ctx_, fonts_.regular, label, cx + 26.0f, cy + 4.0f, ctx_.palette.text);
        const ui::Rect hit{cx, cy, 32.0f + ui::text_width(fonts_.regular, label), 26.0f};
        if (ctx_.input.pressed && ui::contains(hit, ctx_.input.mouse_x, ctx_.input.mouse_y)) value = !value;
    };
    float cx = kPad;
    checkbox("Аппаратный watchdog", option_hw_wdg_, cx, y);
    checkbox("Сброс при входе в Standby", option_rst_standby_, cx, y);
    checkbox("Сброс при входе в Stop", option_rst_stop_, cx, y);
    y += 32.0f;

    ui::draw_text(ctx_, fonts_.regular, "USER, hex", kPad, y + 6.0f, ctx_.palette.text_dim);
    option_field_ = ui::Rect{kPad + 90.0f, y, 120.0f, kFieldH};
    if (ctx_.input.pressed && ui::contains(option_field_, ctx_.input.mouse_x, ctx_.input.mouse_y)) option_focus_ = true;
    if (ctx_.input.pressed && !ui::contains(option_field_, ctx_.input.mouse_x, ctx_.input.mouse_y)) option_focus_ = false;
    draw_field(option_field_, option_input_, option_focus_, "0x00..0xff");
    if (ui::button(ctx_, "opt_write", ui::Rect{option_field_.x + option_field_.w + 10.0f, y, 170.0f, kFieldH},
                   "Записать option bytes", !state_.busy)) {
        emit(Action::OptionWrite);
    }
    (void)w;
}

void FlashWindow::draw_status() {
    const float w = static_cast<float>(width_);
    const float y = static_cast<float>(height_) - kStatusH;
    ui::fill_rect(ctx_, ui::Rect{0, y, w, kStatusH}, ctx_.palette.panel_bg);
    std::string text = state_.status;
    if (text.empty()) text = state_.busy ? "операция выполняется..." : "готово";
    ui::draw_text(ctx_, fonts_.regular, text, kPad, y + 5.0f, ctx_.palette.text_dim);
}

} // namespace ide
