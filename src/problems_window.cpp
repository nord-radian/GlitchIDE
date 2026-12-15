#include "problems_window.hpp"

#include <algorithm>

namespace ide {

namespace {

constexpr float kHeaderH = 52.0f;
constexpr float kStatusH = 26.0f;
constexpr float kPad = 16.0f;
constexpr float kRowH = 44.0f;

SDL_Color severity_color(const ui::Palette& p, int severity) {
    switch (severity) {
        case 1: return SDL_Color{220, 70, 70, 255};
        case 2: return SDL_Color{214, 170, 60, 255};
        case 3: return p.accent;
        default: return p.text_dim;
    }
}

std::string severity_name(int severity) {
    switch (severity) {
        case 1: return "ошибка";
        case 2: return "предупреждение";
        case 3: return "информация";
        default: return "подсказка";
    }
}

std::string tail(const std::string& path) {
    const std::size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

// Cuts the text to the width, with an ellipsis.
std::string fit(TTF_Font* font, const std::string& text, float max_w) {
    if (ui::text_width(font, text) <= max_w) return text;
    std::string out = text;
    while (!out.empty() && ui::text_width(font, out + "...") > max_w) out.pop_back();
    while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80) out.pop_back();
    return out + "...";
}

} // namespace

bool ProblemsWindow::open(const ui::Palette& palette, const ui::Fonts& fonts) {
    if (window_) return true;
    window_ = SDL_CreateWindow("Glitch IDE - проблемы", width_, height_,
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

void ProblemsWindow::close() {
    if (renderer_) SDL_DestroyRenderer(renderer_);
    if (window_) SDL_DestroyWindow(window_);
    renderer_ = nullptr;
    window_ = nullptr;
}

void ProblemsWindow::set_list(std::vector<lsp::Diagnostic> diagnostics) {
    diagnostics_ = std::move(diagnostics);
    const int max_scroll = std::max(0, static_cast<int>(diagnostics_.size()) - 1);
    scroll_ = std::clamp(scroll_, 0, max_scroll);
}

void ProblemsWindow::handle_event(const SDL_Event& raw) {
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
        case SDL_EVENT_MOUSE_WHEEL:
            scroll_ = std::max(0, scroll_ - static_cast<int>(e.wheel.y) * 3);
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            if (e.button.button != SDL_BUTTON_LEFT) break;
            ctx_.input.mouse_x = e.button.x;
            ctx_.input.mouse_y = e.button.y;
            ctx_.input.down = true;
            ctx_.input.pressed = true;
            if (!select_) break;
            for (const auto& [rect, index] : rows_) {
                if (ui::contains(rect, e.button.x, e.button.y) && index < diagnostics_.size()) {
                    select_(diagnostics_[index]);
                    break;
                }
            }
            break;
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.button != SDL_BUTTON_LEFT) break;
            ctx_.input.down = false;
            ctx_.input.released = true;
            break;
        default:
            break;
    }
}

void ProblemsWindow::frame() {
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

void ProblemsWindow::draw_header() {
    const float w = static_cast<float>(width_);
    ui::fill_rect(ctx_, ui::Rect{0, 0, w, kHeaderH}, ctx_.palette.panel_bg);
    ui::draw_text(ctx_, fonts_.bold, "Проблемы (clangd)", kPad, 16.0f, ctx_.palette.text);
}

void ProblemsWindow::draw_list() {
    rows_.clear();
    const float w = static_cast<float>(width_);
    const float bottom = static_cast<float>(height_) - kStatusH;
    float y = kHeaderH + 8.0f;
    if (diagnostics_.empty()) {
        ui::draw_text(ctx_, fonts_.regular, "проблем нет: clangd ничего не сообщил", kPad, y,
                      ctx_.palette.text_dim);
        return;
    }
    scroll_ = std::min(scroll_, static_cast<int>(diagnostics_.size()) - 1);
    for (std::size_t i = static_cast<std::size_t>(scroll_); i < diagnostics_.size() && y + kRowH <= bottom; ++i) {
        const lsp::Diagnostic& d = diagnostics_[i];
        const ui::Rect row{kPad, y, w - 2 * kPad, kRowH - 6.0f};
        ui::fill_rect(ctx_, row, ctx_.palette.panel_bg);
        if (ui::contains(row, ctx_.input.mouse_x, ctx_.input.mouse_y)) {
            ui::stroke_rect(ctx_, row, ctx_.palette.accent);
        }
        const SDL_Color color = severity_color(ctx_.palette, d.severity);
        ui::fill_rounded_rect(ctx_, ui::Rect{row.x + 8.0f, row.y + 9.0f, 8.0f, 8.0f}, 4.0f, color);
        const std::string place = tail(d.file) + ":" + std::to_string(d.line + 1) + ":" + std::to_string(d.column + 1);
        ui::draw_text(ctx_, fonts_.mono, place, row.x + 24.0f, row.y + 3.0f, ctx_.palette.text_dim);
        const float place_w = ui::text_width(fonts_.mono, place);
        ui::draw_text(ctx_, fonts_.regular, severity_name(d.severity), row.x + 32.0f + place_w, row.y + 3.0f, color);
        ui::draw_text(ctx_, fonts_.regular, fit(fonts_.regular, d.message, row.w - 20.0f), row.x + 24.0f,
                      row.y + 21.0f, ctx_.palette.text);
        rows_.emplace_back(row, i);
        y += kRowH;
    }
}

void ProblemsWindow::draw_status() {
    const float w = static_cast<float>(width_);
    const float y = static_cast<float>(height_) - kStatusH;
    ui::fill_rect(ctx_, ui::Rect{0, y, w, kStatusH}, ctx_.palette.panel_bg);
    std::string text = std::to_string(diagnostics_.size()) + " диагностик";
    if (!diagnostics_.empty()) text += "   клик по строке открывает место";
    ui::draw_text(ctx_, fonts_.regular, text, kPad, y + 5.0f, ctx_.palette.text_dim);
}

} // namespace ide
