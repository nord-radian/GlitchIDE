#include "search_window.hpp"

#include <algorithm>
#include <filesystem>

namespace ide {

namespace {

constexpr float kPad = 16.0f;
constexpr float kHeaderH = 52.0f;
constexpr float kQueryH = 34.0f;
constexpr float kStatusH = 28.0f;
constexpr float kRowH = 24.0f;

std::string tail_path(const std::string& path) {
    return std::filesystem::u8path(path).filename().u8string();
}

std::string fit(TTF_Font* font, const std::string& text, float max_w) {
    if (ui::text_width(font, text) <= max_w) return text;
    std::string out = text;
    while (!out.empty() && ui::text_width(font, out + "...") > max_w) out.pop_back();
    while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80) out.pop_back();
    return out + "...";
}

void set_color(SDL_Renderer* r, SDL_Color c) { SDL_SetRenderDrawColor(r, c.r, c.g, c.b, c.a); }

} // namespace

bool SearchWindow::open(const ui::Palette& palette, const ui::Fonts& fonts) {
    if (window_) return true;
    window_ = SDL_CreateWindow("Glitch IDE - поиск по проекту", width_, height_,
                               SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window_) return false;
    SDL_SetWindowMinimumSize(window_, 640, 320);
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
    SDL_StartTextInput(window_);
    return true;
}

void SearchWindow::close() {
    if (renderer_) SDL_DestroyRenderer(renderer_);
    if (window_) SDL_DestroyWindow(window_);
    renderer_ = nullptr;
    window_ = nullptr;
}

void SearchWindow::set_results(std::vector<search::Match> matches, bool truncated, std::size_t files_scanned) {
    matches_ = std::move(matches);
    truncated_ = truncated;
    files_scanned_ = files_scanned;
    selected_ = matches_.empty() ? -1 : 0;
    scroll_ = 0;
    status_error_ = false;
    status_ = "Найдено: " + std::to_string(matches_.size());
    if (truncated_) status_ += " (показаны первые)";
    status_ += "  файлов: " + std::to_string(files_scanned_);
}

void SearchWindow::set_status(const std::string& text, bool error) {
    status_ = text;
    status_error_ = error;
}

void SearchWindow::run_search() {
    if (on_search_) on_search_(query_.text(), case_sensitive_);
}

void SearchWindow::open_selected() {
    if (selected_ < 0 || selected_ >= static_cast<int>(matches_.size())) return;
    if (on_open_) on_open_(matches_[static_cast<std::size_t>(selected_)]);
}

void SearchWindow::handle_event(const SDL_Event& raw) {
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
            break;
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.button != SDL_BUTTON_LEFT) break;
            ctx_.input.mouse_x = e.button.x;
            ctx_.input.mouse_y = e.button.y;
            ctx_.input.down = false;
            ctx_.input.released = true;
            break;
        case SDL_EVENT_TEXT_INPUT:
            if (query_focused_) query_.insert(e.text.text);
            break;
        case SDL_EVENT_KEY_DOWN: {
            const SDL_Keymod mod = static_cast<SDL_Keymod>(e.key.mod);
            const bool ctrl = (mod & SDL_KMOD_CTRL) != 0;
            if (e.key.key == SDLK_ESCAPE) {
                close_requested_ = true;
                break;
            }
            if (e.key.key == SDLK_TAB) {
                query_focused_ = !query_focused_;
                break;
            }
            if (e.key.key == SDLK_DOWN) {
                if (!matches_.empty()) {
                    selected_ = std::min(static_cast<int>(matches_.size()) - 1, selected_ + 1);
                    query_focused_ = false;
                }
                break;
            }
            if (e.key.key == SDLK_UP) {
                if (!matches_.empty()) {
                    selected_ = std::max(0, selected_ - 1);
                    query_focused_ = false;
                }
                break;
            }
            if (e.key.key == SDLK_RETURN || e.key.key == SDLK_KP_ENTER) {
                if (query_focused_) run_search();
                else open_selected();
                break;
            }
            if (ctrl && e.key.key == SDLK_F) {
                query_focused_ = true;
                break;
            }
            if (query_focused_) {
                query_.key(e.key.key, mod);
            }
            break;
        }
        default:
            break;
    }
}

void SearchWindow::frame() {
    if (!window_) return;
    SDL_GetRenderOutputSize(renderer_, &width_, &height_);
    ctx_.screen_h = static_cast<float>(height_);
    SDL_SetRenderDrawColor(renderer_, ctx_.palette.window_bg.r, ctx_.palette.window_bg.g,
                           ctx_.palette.window_bg.b, 255);
    SDL_RenderClear(renderer_);
    ui::begin_frame(ctx_);
    draw();
    ui::end_frame(ctx_);
    SDL_RenderPresent(renderer_);
    ctx_.input.pressed = false;
    ctx_.input.released = false;
}

void SearchWindow::draw() {
    rows_.clear();
    const float w = static_cast<float>(width_);
    const float h = static_cast<float>(height_);

    ui::fill_rect(ctx_, ui::Rect{0, 0, w, kHeaderH}, ctx_.palette.panel_bg);
    ui::draw_text(ctx_, fonts_.bold, "Поиск по проекту", kPad, 16.0f, ctx_.palette.text);

    const float query_y = kHeaderH + 10.0f;
    const float label_w = 58.0f;
    const float btn_w = 90.0f;
    const float check_w = 170.0f;
    const float input_x = kPad + label_w;
    const float input_w = std::max(120.0f, w - kPad - label_w - check_w - btn_w - kPad - 16.0f);
    ui::draw_text(ctx_, fonts_.regular, "Запрос:", kPad, query_y + 7.0f, ctx_.palette.text_dim);

    const ui::Rect input_r{input_x, query_y, input_w, kQueryH};
    // Draw input box
    const bool hovered_input = ui::contains(input_r, ctx_.input.mouse_x, ctx_.input.mouse_y);
    ui::fill_rounded_rect(ctx_, input_r, 4.0f, ctx_.palette.button_bg);
    set_color(renderer_, (query_focused_ || hovered_input) ? ctx_.palette.accent : ctx_.palette.panel_border);
    SDL_FRect outline{input_r.x, input_r.y, input_r.w, input_r.h};
    SDL_RenderRect(renderer_, &outline);
    if (ctx_.input.pressed && hovered_input) query_focused_ = true;

    const std::string qtext = query_.text();
    const std::string shown = qtext.empty() && !query_focused_ ? std::string() : qtext;
    ui::draw_text(ctx_, fonts_.mono, fit(fonts_.mono, shown, input_r.w - 16.0f), input_r.x + 8.0f, input_r.y + 7.0f, ctx_.palette.text);
    if (query_focused_) {
        // caret at end (simple)
        const float caret_x = input_r.x + 8.0f + ui::text_width(fonts_.mono, shown);
        set_color(renderer_, ctx_.palette.text);
        SDL_RenderLine(renderer_, caret_x, input_r.y + 6.0f, caret_x, input_r.y + input_r.h - 6.0f);
    }

    // checkbox
    const ui::Rect check_r{input_x + input_w + 12.0f, query_y + 6.0f, 18.0f, 18.0f};
    ui::fill_rounded_rect(ctx_, check_r, 3.0f, ctx_.palette.button_bg);
    set_color(renderer_, ctx_.palette.panel_border);
    SDL_FRect coutline{check_r.x, check_r.y, check_r.w, check_r.h};
    SDL_RenderRect(renderer_, &coutline);
    if (case_sensitive_) {
        ui::fill_rounded_rect(ctx_, ui::Rect{check_r.x + 4, check_r.y + 4, 10, 10}, 2.0f, ctx_.palette.accent);
    }
    ui::draw_text(ctx_, fonts_.regular, "Учитывать регистр", check_r.x + 24.0f, query_y + 7.0f, ctx_.palette.text);
    const ui::Rect check_hit{check_r.x, query_y, check_w - 8.0f, kQueryH};
    if (ctx_.input.released && ui::contains(check_hit, ctx_.input.mouse_x, ctx_.input.mouse_y)) {
        case_sensitive_ = !case_sensitive_;
    }

    // search button
    const ui::Rect btn_r{w - kPad - btn_w, query_y + 2.0f, btn_w, 30.0f};
    const bool btn_hover = ui::contains(btn_r, ctx_.input.mouse_x, ctx_.input.mouse_y);
    ui::fill_rounded_rect(ctx_, btn_r, 4.0f, btn_hover ? ctx_.palette.button_hover : ctx_.palette.button_bg);
    set_color(renderer_, btn_hover ? ctx_.palette.accent : ctx_.palette.panel_border);
    SDL_FRect bout{btn_r.x, btn_r.y, btn_r.w, btn_r.h};
    SDL_RenderRect(renderer_, &bout);
    const char* blabel = "Найти";
    const float blw = ui::text_width(fonts_.regular, blabel);
    ui::draw_text(ctx_, fonts_.regular, blabel, btn_r.x + (btn_r.w - blw) / 2.0f, btn_r.y + 6.0f, ctx_.palette.text);
    if (ctx_.input.released && btn_hover) {
        query_focused_ = true;
        run_search();
    }

    // Results list
    const float list_top = query_y + kQueryH + 14.0f;
    const float list_bottom = h - kStatusH - 6.0f;
    const ui::Rect list_r{kPad, list_top, w - 2 * kPad, std::max(0.0f, list_bottom - list_top)};
    ui::fill_rect(ctx_, list_r, ctx_.palette.panel_bg);
    set_color(renderer_, ctx_.palette.panel_border);
    SDL_FRect lout{list_r.x, list_r.y, list_r.w, list_r.h};
    SDL_RenderRect(renderer_, &lout);

    if (matches_.empty()) {
        ui::draw_text(ctx_, fonts_.regular, query_.text().empty() ? "Введите запрос и нажмите «Найти»" : "Совпадений нет",
                      list_r.x + 10.0f, list_r.y + 10.0f, ctx_.palette.text_dim);
    } else {
        const int visible = std::max(1, static_cast<int>(list_r.h / kRowH));
        const int max_scroll = std::max(0, static_cast<int>(matches_.size()) - visible);
        scroll_ = std::clamp(scroll_, 0, max_scroll);
        if (selected_ >= 0) {
            if (selected_ < scroll_) scroll_ = selected_;
            if (selected_ >= scroll_ + visible) scroll_ = selected_ - visible + 1;
        }

        float y = list_r.y + 2.0f;
        for (int i = scroll_; i < static_cast<int>(matches_.size()) && y + kRowH <= list_r.y + list_r.h - 2.0f; ++i) {
            const search::Match& m = matches_[static_cast<std::size_t>(i)];
            const ui::Rect row{list_r.x + 2.0f, y, list_r.w - 4.0f, kRowH - 2.0f};
            const bool row_hover = ui::contains(row, ctx_.input.mouse_x, ctx_.input.mouse_y);
            if (i == selected_) ui::fill_rect(ctx_, row, ctx_.palette.button_active);
            else if (row_hover) ui::fill_rect(ctx_, row, ctx_.palette.button_hover);

            const std::string prefix = m.file + ":" + std::to_string(m.line) + ":";
            const float prefix_w = ui::text_width(fonts_.mono, prefix + " ");
            ui::draw_text(ctx_, fonts_.mono, prefix, row.x + 6.0f, row.y + 3.0f, ctx_.palette.accent);
            const float text_max = std::max(20.0f, row.w - 12.0f - prefix_w);
            ui::draw_text(ctx_, fonts_.regular, fit(fonts_.regular, m.text, text_max), row.x + 6.0f + prefix_w, row.y + 3.0f,
                          ctx_.palette.text);

            rows_.push_back({row, i});
            if (ctx_.input.released && row_hover) {
                selected_ = i;
                query_focused_ = false;
                open_selected();
            }
            y += kRowH;
        }
    }

    // status
    const ui::Rect status_r{0, h - kStatusH, w, kStatusH};
    ui::fill_rect(ctx_, status_r, ctx_.palette.panel_bg);
    const std::string st = status_.empty() ? std::string("Ctrl+Enter/Найти - искать, Enter - открыть, Esc - закрыть") : status_;
    ui::draw_text(ctx_, fonts_.regular, fit(fonts_.regular, st, w - 2 * kPad), kPad, h - kStatusH + 6.0f,
                  status_error_ ? SDL_Color{220, 80, 80, 255} : ctx_.palette.text_dim);
}

} // namespace ide
