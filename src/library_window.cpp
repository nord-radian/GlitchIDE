#include "library_window.hpp"

#include <algorithm>
#include <cstdio>

namespace ide {

namespace {

constexpr float kPad = 16.0f;
constexpr float kHeaderH = 52.0f;
constexpr float kStatusH = 28.0f;
constexpr float kRowH = 30.0f;
constexpr float kInputH = 30.0f;

std::string source_label(const std::string& s) {
    if (s == "local") return "локальная";
    if (s == "zip_file") return "zip";
    if (s == "zip_url") return "url";
    return s.empty() ? "-" : s;
}

} // namespace

bool LibraryWindow::open(const ui::Palette& palette, const ui::Fonts& fonts) {
    if (window_) return true;
    window_ = SDL_CreateWindow("Glitch IDE - библиотеки", width_, height_,
                               SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window_) return false;
    SDL_SetWindowMinimumSize(window_, 700, 420);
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

void LibraryWindow::close() {
    if (renderer_) SDL_DestroyRenderer(renderer_);
    if (window_) SDL_DestroyWindow(window_);
    renderer_ = nullptr;
    window_ = nullptr;
}

void LibraryWindow::set_libraries(std::vector<library::Library> libs) {
    libs_ = std::move(libs);
    if (libs_.empty()) selected_ = static_cast<std::size_t>(-1);
    else if (selected_ >= libs_.size()) selected_ = libs_.size() - 1;
}

void LibraryWindow::set_status(const std::string& text, bool error) {
    status_ = text;
    status_error_ = error;
}

void LibraryWindow::handle_event(const SDL_Event& raw) {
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
            scroll_ -= static_cast<float>(e.wheel.y) * kRowH * 2.0f;
            if (scroll_ < 0.0f) scroll_ = 0.0f;
            break;
        case SDL_EVENT_TEXT_INPUT:
            if (focus_ == "url") url_.insert(e.text.text);
            else if (focus_ == "name") name_.insert(e.text.text);
            else if (focus_ == "version") version_.insert(e.text.text);
            else if (focus_ == "sha256") sha256_.insert(e.text.text);
            break;
        case SDL_EVENT_KEY_DOWN: {
            const SDL_Keymod mod = static_cast<SDL_Keymod>(e.key.mod);
            if (focus_ == "url") url_.key(e.key.key, mod);
            else if (focus_ == "name") name_.key(e.key.key, mod);
            else if (focus_ == "version") version_.key(e.key.key, mod);
            else if (focus_ == "sha256") sha256_.key(e.key.key, mod);
            if (e.key.key == SDLK_TAB) {
                if (focus_ == "url") focus_ = "name";
                else if (focus_ == "name") focus_ = "version";
                else if (focus_ == "version") focus_ = "sha256";
                else focus_ = "url";
            }
            break;
        }
        default:
            break;
    }
}

bool LibraryWindow::save_screenshot(const std::string& path) {
    if (!renderer_) return false;
    SDL_Surface* pixels = SDL_RenderReadPixels(renderer_, nullptr);
    if (!pixels) return false;
    const bool ok = SDL_SaveBMP(pixels, path.c_str());
    SDL_DestroySurface(pixels);
    return ok;
}

void LibraryWindow::frame() {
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

void LibraryWindow::draw_input(ui::Rect r, const std::string& id, const std::string& label, ui::LineEdit& edit) {
    ui::draw_text(ctx_, fonts_.regular, label, r.x, r.y + 6.0f, ctx_.palette.text_dim);
    const float label_w = std::max(58.0f, ui::text_width(fonts_.regular, label) + 8.0f);
    ui::Rect box{r.x + label_w, r.y, r.w - label_w, r.h};
    const bool focused = (focus_ == id);
    ui::fill_rounded_rect(ctx_, box, 4.0f, focused ? ctx_.palette.button_hover : ctx_.palette.panel_bg);
    ui::stroke_rect(ctx_, box, focused ? ctx_.palette.accent : ctx_.palette.panel_border);
    if (ctx_.input.pressed && ui::contains(box, ctx_.input.mouse_x, ctx_.input.mouse_y)) focus_ = id;
    const std::string text = edit.text();
    const float tx = box.x + 8.0f;
    const float ty = box.y + 6.0f;
    ui::draw_text(ctx_, fonts_.regular, text.empty() ? std::string() : text, tx, ty, ctx_.palette.text);
    if (focused) {
        // simple caret at end
        const float tw = ui::text_width(fonts_.regular, text);
        const SDL_FRect caret{tx + tw + 1.0f, box.y + 5.0f, 1.0f, box.h - 10.0f};
        SDL_SetRenderDrawColor(renderer_, ctx_.palette.text.r, ctx_.palette.text.g, ctx_.palette.text.b, 255);
        SDL_RenderFillRect(renderer_, &caret);
    }
}

void LibraryWindow::draw() {
    const float w = static_cast<float>(width_);
    const float h = static_cast<float>(height_);

    ui::fill_rect(ctx_, ui::Rect{0, 0, w, kHeaderH}, ctx_.palette.panel_bg);
    std::string title = "Библиотеки проекта";
    if (!project_name_.empty()) title += " — " + project_name_;
    ui::draw_text(ctx_, fonts_.bold, title, kPad, 16.0f, ctx_.palette.text);

    const float buttons_y = kHeaderH + 8.0f;
    const float bh = 30.0f;
    float bx = kPad;
    if (ui::button(ctx_, "lib_add_folder", ui::Rect{bx, buttons_y, 140.0f, bh}, "Добавить папку...")) {
        if (on_add_folder_) on_add_folder_();
    }
    bx += 148.0f;
    if (ui::button(ctx_, "lib_add_zip", ui::Rect{bx, buttons_y, 130.0f, bh}, "Добавить ZIP...")) {
        if (on_add_zip_) on_add_zip_();
    }
    bx += 138.0f;
    if (ui::button(ctx_, "lib_add_url", ui::Rect{bx, buttons_y, 150.0f, bh}, "Добавить по URL...")) {
        if (on_add_url_) on_add_url_();
    }
    bx += 158.0f;
    if (ui::button(ctx_, "lib_refresh", ui::Rect{bx, buttons_y, 100.0f, bh}, "Обновить")) {
        if (on_refresh_) on_refresh_();
    }

    const float inputs_y1 = buttons_y + bh + 10.0f;
    const float name_w = 260.0f;
    draw_input(ui::Rect{kPad, inputs_y1, w - kPad * 2.0f - name_w - 10.0f, kInputH}, "url", "URL/путь:", url_);
    draw_input(ui::Rect{w - kPad - name_w, inputs_y1, name_w, kInputH}, "name", "Имя:", name_);

    const float inputs_y2 = inputs_y1 + kInputH + 8.0f;
    const float ver_w = 220.0f;
    draw_input(ui::Rect{kPad, inputs_y2, ver_w, kInputH}, "version", "Версия:", version_);
    draw_input(ui::Rect{kPad + ver_w + 10.0f, inputs_y2, w - kPad * 2.0f - ver_w - 10.0f, kInputH}, "sha256", "SHA256:", sha256_);

    const float actions_y = inputs_y2 + kInputH + 8.0f;
    float ax = kPad;
    const bool has_sel = has_selection();
    const library::Library* sel = selected_lib();
    const bool can_reinstall = has_sel && sel && sel->managed && !sel->source.empty();
    if (ui::button(ctx_, "lib_toggle", ui::Rect{ax, actions_y, 110.0f, bh}, "Вкл/выкл", has_sel)) {
        if (on_toggle_) on_toggle_();
    }
    ax += 118.0f;
    if (ui::button(ctx_, "lib_remove", ui::Rect{ax, actions_y, 100.0f, bh}, "Удалить", has_sel)) {
        if (on_remove_) on_remove_();
    }
    ax += 108.0f;
    if (ui::button(ctx_, "lib_reinstall", ui::Rect{ax, actions_y, 190.0f, bh}, "Переустановить/Обновить", can_reinstall)) {
        if (on_reinstall_) on_reinstall_();
    }
    ax += 198.0f;
    if (ui::button(ctx_, "lib_open", ui::Rect{ax, actions_y, 130.0f, bh}, "Открыть папку", has_sel)) {
        if (on_open_folder_) on_open_folder_();
    }

    const float list_top = actions_y + bh + 12.0f;
    const float list_bottom = h - kStatusH - 8.0f;
    ui::draw_text(ctx_, fonts_.bold, "Имя", kPad, list_top, ctx_.palette.text_dim);
    ui::draw_text(ctx_, fonts_.bold, "Источник", kPad + 200.0f, list_top, ctx_.palette.text_dim);
    ui::draw_text(ctx_, fonts_.bold, "Версия", kPad + 320.0f, list_top, ctx_.palette.text_dim);
    ui::draw_text(ctx_, fonts_.bold, "SHA256", kPad + 420.0f, list_top, ctx_.palette.text_dim);
    ui::draw_text(ctx_, fonts_.bold, "Статус", kPad + 520.0f, list_top, ctx_.palette.text_dim);
    ui::draw_text(ctx_, fonts_.bold, "Расположение", kPad + 650.0f, list_top, ctx_.palette.text_dim);

    const float rows_y = list_top + 24.0f;
    const float view_h = std::max(0.0f, list_bottom - rows_y);
    const float total_h = static_cast<float>(libs_.size()) * kRowH;
    if (scroll_ > std::max(0.0f, total_h - view_h)) scroll_ = std::max(0.0f, total_h - view_h);
    if (scroll_ < 0.0f) scroll_ = 0.0f;

    const SDL_Rect clip{static_cast<int>(kPad - 4.0f), static_cast<int>(rows_y), static_cast<int>(w - kPad * 2.0f + 8.0f), static_cast<int>(view_h)};
    SDL_SetRenderClipRect(renderer_, &clip);

    for (std::size_t i = 0; i < libs_.size(); ++i) {
        const float y = rows_y + static_cast<float>(i) * kRowH - scroll_;
        if (y + kRowH < rows_y - 2.0f || y > list_bottom) continue;
        ui::Rect row{kPad, y, w - kPad * 2.0f, kRowH - 2.0f};
        const bool is_sel = (i == selected_);
        if (is_sel) ui::fill_rounded_rect(ctx_, row, 4.0f, ctx_.palette.button_active);
        if (ctx_.input.pressed && ui::contains(row, ctx_.input.mouse_x, ctx_.input.mouse_y)) {
            selected_ = i;
        }
        const library::Library& lib = libs_[i];
        const SDL_Color color = lib.missing ? ctx_.palette.text_dim : ctx_.palette.text;
        ui::draw_text(ctx_, fonts_.regular, lib.name, row.x + 6.0f, y + 6.0f, color);
        ui::draw_text(ctx_, fonts_.regular, source_label(lib.source) + (lib.managed ? "" : " (неупр.)"), row.x + 200.0f, y + 6.0f, color);
        ui::draw_text(ctx_, fonts_.regular, lib.version.empty() ? std::string("-") : lib.version, row.x + 320.0f, y + 6.0f, color);
        const std::string sha = library::short_sha256(lib.sha256);
        ui::draw_text(ctx_, fonts_.regular, sha.empty() ? std::string("-") : sha, row.x + 420.0f, y + 6.0f, ctx_.palette.text_dim);
        std::string st = lib.enabled ? "вкл" : "выкл";
        if (lib.missing) st = "нет папки";
        const SDL_Color st_color = lib.missing ? SDL_Color{220, 120, 80, 255}
                                 : (lib.enabled ? SDL_Color{120, 200, 140, 255} : color);
        ui::draw_text(ctx_, fonts_.regular, st, row.x + 520.0f, y + 6.0f, st_color);
        std::string loc = lib.location;
        if (loc.size() > 42) loc = loc.substr(0, 39) + "...";
        ui::draw_text(ctx_, fonts_.regular, loc, row.x + 650.0f, y + 6.0f, ctx_.palette.text_dim);
    }

    SDL_SetRenderClipRect(renderer_, nullptr);

    ui::fill_rect(ctx_, ui::Rect{0, h - kStatusH, w, kStatusH}, ctx_.palette.panel_bg);
    const std::string st = status_.empty() ? std::string("Готово") : status_;
    ui::draw_text(ctx_, fonts_.regular, st, kPad, h - kStatusH + 6.0f,
                  status_error_ ? SDL_Color{220, 90, 90, 255} : ctx_.palette.text_dim);
}

} // namespace ide
