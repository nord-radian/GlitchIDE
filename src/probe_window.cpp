#include "probe_window.hpp"

namespace ide {

namespace {

constexpr float kHeaderH = 52.0f;
constexpr float kStatusH = 26.0f;
constexpr float kPad = 16.0f;
constexpr float kRowH = 48.0f;
constexpr float kSectionH = 28.0f;

} // namespace

bool ProbeWindow::open(const ui::Palette& palette, const ui::Fonts& fonts) {
    if (window_) return true;
    window_ = SDL_CreateWindow("Glitch IDE - программаторы", width_, height_,
                               SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window_) return false;
    SDL_SetWindowMinimumSize(window_, 520, 320);
    renderer_ = SDL_CreateRenderer(window_, nullptr);
    if (!renderer_) {
        SDL_DestroyWindow(window_);
        window_ = nullptr;
        return false;
    }
    SDL_SetRenderVSync(renderer_, 0);
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
    fonts_ = fonts;
    ctx_.renderer = renderer_;
    ctx_.fonts = &fonts_;
    ctx_.palette = palette;
    close_requested_ = false;
    return true;
}

void ProbeWindow::close() {
    if (renderer_) SDL_DestroyRenderer(renderer_);
    if (window_) SDL_DestroyWindow(window_);
    renderer_ = nullptr;
    window_ = nullptr;
}

void ProbeWindow::set_list(std::vector<probe::Programmer> programmers, std::vector<std::string> ports) {
    programmers_ = std::move(programmers);
    ports_ = std::move(ports);
}

void ProbeWindow::set_selected(const std::string& serial, const std::string& port) {
    selected_serial_ = serial;
    selected_port_ = port;
}

void ProbeWindow::handle_event(const SDL_Event& raw) {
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
            if (!select_) break;
            for (const auto& [rect, index] : rows_) {
                if (ui::contains(rect, e.button.x, e.button.y)) {
                    select_(programmers_[index]);
                    break;
                }
            }
            break;
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.button != SDL_BUTTON_LEFT) break;
            ctx_.input.mouse_x = e.button.x;
            ctx_.input.mouse_y = e.button.y;
            ctx_.input.down = false;
            ctx_.input.released = true;
            break;
        default:
            break;
    }
}

bool ProbeWindow::save_screenshot(const std::string& path) {
    if (!renderer_) return false;
    SDL_Surface* pixels = SDL_RenderReadPixels(renderer_, nullptr);
    if (!pixels) return false;
    const bool ok = SDL_SaveBMP(pixels, path.c_str());
    SDL_DestroySurface(pixels);
    return ok;
}

void ProbeWindow::frame() {
    if (!window_) return;
    SDL_GetRenderOutputSize(renderer_, &width_, &height_);
    ctx_.screen_h = static_cast<float>(height_);
    SDL_SetRenderDrawColor(renderer_, ctx_.palette.window_bg.r, ctx_.palette.window_bg.g,
                           ctx_.palette.window_bg.b, 255);
    SDL_RenderClear(renderer_);
    ui::begin_frame(ctx_);
    draw_header();
    draw_list();
    draw_status();
    ui::end_frame(ctx_);
    SDL_RenderPresent(renderer_);
    ctx_.input.pressed = false;
    ctx_.input.released = false;
}

void ProbeWindow::draw_header() {
    const float w = static_cast<float>(width_);
    ui::fill_rect(ctx_, ui::Rect{0, 0, w, kHeaderH}, ctx_.palette.panel_bg);
    ui::draw_text(ctx_, fonts_.bold, "Программаторы и порты", kPad, 16.0f, ctx_.palette.text);
    const ui::Rect refresh{w - kPad - 140.0f, 11.0f, 140.0f, 30.0f};
    if (ui::button(ctx_, "probe_refresh", refresh, "Обновить") && refresh_) refresh_();
}

void ProbeWindow::draw_list() {
    rows_.clear();
    const float w = static_cast<float>(width_);
    const float bottom = static_cast<float>(height_) - kStatusH;
    float y = kHeaderH + 8.0f;

    ui::draw_text(ctx_, fonts_.bold, "Программаторы", kPad, y, ctx_.palette.text_dim);
    y += kSectionH;
    if (programmers_.empty()) {
        ui::draw_text(ctx_, fonts_.regular, "не найдено: подключите USB-программатор", kPad, y,
                      ctx_.palette.text_dim);
        y += kRowH;
    }
    for (std::size_t i = 0; i < programmers_.size() && y + kRowH <= bottom; ++i) {
        const probe::Programmer& p = programmers_[i];
        const ui::Rect row{kPad, y, w - 2 * kPad, kRowH - 6.0f};
        ui::fill_rect(ctx_, row, ctx_.palette.panel_bg);
        const bool chosen = !p.serial.empty() ? p.serial == selected_serial_ : p.port == selected_port_;
        if (chosen) ui::stroke_rect(ctx_, row, ctx_.palette.accent);
        ui::draw_text(ctx_, fonts_.regular, p.name, row.x + 12.0f, row.y + 4.0f, ctx_.palette.text);
        std::string details = p.vid_pid;
        if (!p.serial.empty()) details += "   серийный номер " + p.serial;
        if (!p.port.empty()) details += "   порт " + p.port;
        ui::draw_text(ctx_, fonts_.mono, details, row.x + 12.0f, row.y + 22.0f, ctx_.palette.text_dim);
        rows_.emplace_back(row, i);
        y += kRowH;
    }

    y += 8.0f;
    if (y + kSectionH <= bottom) {
        ui::draw_text(ctx_, fonts_.bold, "COM-порты", kPad, y, ctx_.palette.text_dim);
        y += kSectionH;
    }
    if (ports_.empty() && y + kRowH <= bottom) {
        ui::draw_text(ctx_, fonts_.regular, "портов нет", kPad, y, ctx_.palette.text_dim);
    }
    for (const std::string& port : ports_) {
        if (y + 22.0f > bottom) break;
        const bool chosen = port == selected_port_;
        ui::draw_text(ctx_, fonts_.mono, (chosen ? "> " : "  ") + port, kPad, y,
                      chosen ? ctx_.palette.accent : ctx_.palette.text);
        y += 22.0f;
    }
}

void ProbeWindow::draw_status() {
    const float w = static_cast<float>(width_);
    const float y = static_cast<float>(height_) - kStatusH;
    ui::fill_rect(ctx_, ui::Rect{0, y, w, kStatusH}, ctx_.palette.panel_bg);
    std::string text = "Выбран: ";
    if (!selected_serial_.empty()) text += "серийный номер " + selected_serial_;
    else if (!selected_port_.empty()) text += "порт " + selected_port_;
    else text += "не выбран (берётся первый найденный)";
    ui::draw_text(ctx_, fonts_.regular, text, kPad, y + 5.0f, ctx_.palette.text_dim);
}

} // namespace ide
