#include "start_window.hpp"
#include "gui/tool_icons.hpp"

#include <algorithm>
#include <filesystem>

namespace fs = std::filesystem;

namespace ide {

namespace {

constexpr float kPad = 16.0f;
constexpr float kHeaderH = 56.0f;
constexpr float kFooterH = 56.0f;
constexpr float kRowH = 44.0f;
constexpr float kNameH = 20.0f;

std::string display_name(const std::string& path) {
    const std::string name = fs::u8path(path).filename().u8string();
    return name.empty() ? path : name;
}

} // namespace

bool StartWindow::open(const ui::Palette& palette, const ui::Fonts& fonts) {
    if (window_) return true;
    window_ = SDL_CreateWindow("Glitch IDE - проекты", width_, height_,
                               SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window_) return false;
    SDL_SetWindowMinimumSize(window_, 560, 360);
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
    scroll_ = 0.0f;
    return true;
}

void StartWindow::close() {
    if (renderer_) SDL_DestroyRenderer(renderer_);
    if (window_) SDL_DestroyWindow(window_);
    renderer_ = nullptr;
    window_ = nullptr;
}

void StartWindow::set_entries(std::vector<Entry> entries) {
    entries_ = std::move(entries);
    if (selected_ >= static_cast<int>(entries_.size())) selected_ = static_cast<int>(entries_.size()) - 1;
    if (selected_ < 0 && !entries_.empty()) selected_ = 0;
}

void StartWindow::open_selected() {
    if (selected_ < 0 || selected_ >= static_cast<int>(entries_.size())) return;
    if (on_open_) {
        const std::string path = entries_[selected_].path;
        on_open_(path);
    }
}

void StartWindow::handle_event(const SDL_Event& raw) {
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
            scroll_ -= static_cast<float>(e.wheel.y) * kRowH;
            if (scroll_ < 0.0f) scroll_ = 0.0f;
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            if (e.button.button != SDL_BUTTON_LEFT) break;
            ctx_.input.mouse_x = e.button.x;
            ctx_.input.mouse_y = e.button.y;
            ctx_.input.down = true;
            ctx_.input.pressed = true;
            {
                const float list_top = kHeaderH + 8.0f;
                const float list_bottom = static_cast<float>(height_) - kFooterH - 8.0f;
                const float y = e.button.y;
                const float x = e.button.x;
                if (y >= list_top && y < list_bottom && x >= kPad && x <= static_cast<float>(width_) - kPad) {
                    const int index = static_cast<int>((y - list_top + scroll_) / kRowH);
                    if (index >= 0 && index < static_cast<int>(entries_.size())) {
                        const Uint64 now = SDL_GetTicks();
                        const bool dbl = (index == last_click_index_ && now - last_click_ticks_ <= 400);
                        selected_ = index;
                        last_click_index_ = index;
                        last_click_ticks_ = now;
                        if (dbl) open_selected();
                    }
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
        case SDL_EVENT_KEY_DOWN: {
            const SDL_Keycode key = e.key.key;
            if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                open_selected();
            } else if (key == SDLK_UP) {
                if (!entries_.empty()) {
                    selected_ = std::max(0, (selected_ < 0 ? 0 : selected_ - 1));
                }
            } else if (key == SDLK_DOWN) {
                if (!entries_.empty()) {
                    selected_ = std::min(static_cast<int>(entries_.size()) - 1, (selected_ < 0 ? 0 : selected_ + 1));
                }
            } else if (key == SDLK_DELETE) {
                if (selected_ >= 0 && selected_ < static_cast<int>(entries_.size()) && on_remove_) {
                    const std::string path = entries_[selected_].path;
                    on_remove_(path);
                }
            }
            break;
        }
        default:
            break;
    }
}

bool StartWindow::save_screenshot(const std::string& path) {
    if (!renderer_) return false;
    SDL_Surface* pixels = SDL_RenderReadPixels(renderer_, nullptr);
    if (!pixels) return false;
    const bool ok = SDL_SaveBMP(pixels, path.c_str());
    SDL_DestroySurface(pixels);
    return ok;
}

void StartWindow::frame() {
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

void StartWindow::draw() {
    const float w = static_cast<float>(width_);
    const float h = static_cast<float>(height_);

    ui::fill_rect(ctx_, ui::Rect{0, 0, w, kHeaderH}, ctx_.palette.panel_bg);
    ui::icon(ctx_, ui::Icon::Mark, kPad, 20, ctx_.palette.accent);
    ui::draw_text(ctx_, fonts_.bold, "Glitch IDE", kPad + 28, 8, ctx_.palette.text);
    ui::draw_text(ctx_, fonts_.regular, "Недавние проекты", kPad + 28, 28, ctx_.palette.text_dim);

    // Action buttons (top right).
    const float btn_w = 140.0f;
    const float btn_h = 30.0f;
    const float by = 13.0f;
    const ui::Rect r_new{w - kPad - btn_w, by, btn_w, btn_h};
    const ui::Rect r_folder{w - kPad - 2 * btn_w - 8.0f, by, btn_w, btn_h};
    if (ui::button(ctx_, "start_new", r_new, "Новый проект...") && on_new_) on_new_();
    if (ui::button(ctx_, "start_open_folder", r_folder, "Открыть папку...") && on_open_folder_) on_open_folder_();

    // List.
    const float list_top = kHeaderH + 8.0f;
    const float list_bottom = h - kFooterH - 8.0f;
    const float list_h = std::max(0.0f, list_bottom - list_top);
    const float total_h = static_cast<float>(entries_.size()) * kRowH;
    if (scroll_ > std::max(0.0f, total_h - list_h)) scroll_ = std::max(0.0f, total_h - list_h);
    if (scroll_ < 0.0f) scroll_ = 0.0f;

    // Clip list area by manual bounds (draw only visible rows).
    if (entries_.empty()) {
        ui::draw_text(ctx_, fonts_.regular, "Создайте проект или откройте папку с project.ini.",
                      kPad, list_top + 8.0f, ctx_.palette.text_dim);
    } else {
        const int first = std::max(0, static_cast<int>(scroll_ / kRowH));
        const int last = std::min(static_cast<int>(entries_.size()),
                                  static_cast<int>((scroll_ + list_h) / kRowH) + 2);
        for (int i = first; i < last; ++i) {
            const Entry& entry = entries_[static_cast<std::size_t>(i)];
            const float y = list_top + static_cast<float>(i) * kRowH - scroll_;
            if (y + kRowH < list_top || y > list_bottom) continue;
            const ui::Rect row{kPad, y, w - 2 * kPad, kRowH - 4.0f};
            const bool selected = (i == selected_);
            ui::fill_rect(ctx_, row, selected ? ctx_.palette.button_active : ctx_.palette.panel_bg);
            if (selected) ui::stroke_rect(ctx_, row, ctx_.palette.accent);
            else ui::stroke_rect(ctx_, row, ctx_.palette.panel_border);

            const SDL_Color name_color = entry.exists ? ctx_.palette.text : ctx_.palette.text_dim;
            ui::draw_text(ctx_, fonts_.bold, display_name(entry.path), row.x + 10.0f, row.y + 4.0f, name_color);
            std::string path_text = entry.path;
            if (!entry.exists) path_text += "   (папка не найдена)";
            ui::draw_text(ctx_, fonts_.mono, path_text, row.x + 10.0f, row.y + 22.0f,
                          entry.exists ? ctx_.palette.text_dim : SDL_Color{220, 90, 90, 255});
        }
    }

    // Footer.
    ui::fill_rect(ctx_, ui::Rect{0, h - kFooterH, w, kFooterH}, ctx_.palette.panel_bg);
    ui::fill_rect(ctx_, ui::Rect{0, h - kFooterH, w, 1.0f}, ctx_.palette.panel_border);

    // Checkbox: open last project on startup.
    const ui::Rect box{kPad, h - kFooterH + 18.0f, 18.0f, 18.0f};
    ui::fill_rect(ctx_, box, ctx_.palette.button_bg);
    ui::stroke_rect(ctx_, box, ctx_.palette.panel_border);
    if (open_last_) ui::fill_rect(ctx_, ui::Rect{box.x + 4.0f, box.y + 4.0f, 10.0f, 10.0f}, ctx_.palette.accent);
    const std::string label = "Открывать последний проект при запуске";
    ui::draw_text(ctx_, fonts_.regular, label, box.x + 28.0f, h - kFooterH + 18.0f, ctx_.palette.text);
    const ui::Rect hit{box.x, box.y - 4.0f, 28.0f + ui::text_width(fonts_.regular, label), 28.0f};
    if (ctx_.input.pressed && ui::contains(hit, ctx_.input.mouse_x, ctx_.input.mouse_y)) {
        open_last_ = !open_last_;
        if (on_toggle_open_last_) on_toggle_open_last_(open_last_);
    }

    // Bottom buttons.
    const float fby = h - kFooterH + 13.0f;
    const ui::Rect r_remove{w - kPad - 3 * (btn_w + 8.0f), fby, btn_w, btn_h};
    const ui::Rect r_open{w - kPad - 2 * (btn_w + 8.0f), fby, btn_w, btn_h};
    const ui::Rect r_close{w - kPad - (btn_w + 8.0f) + 8.0f, fby, btn_w, btn_h};
    const bool has_sel = selected_ >= 0 && selected_ < static_cast<int>(entries_.size());
    if (ui::button(ctx_, "start_remove", r_remove, "Удалить из списка", has_sel) && has_sel && on_remove_) {
        const std::string path = entries_[selected_].path;
        on_remove_(path);
    } else if (ui::button(ctx_, "start_open", r_open, "Открыть", has_sel) && has_sel) {
        open_selected();
    }
    if (ui::button(ctx_, "start_close", r_close, "Закрыть")) {
        close_requested_ = true;
    }
}

} // namespace ide
