#include "readiness_window.hpp"

#include <algorithm>

namespace ide {

namespace {

constexpr float kHeaderH = 52.0f;
constexpr float kStatusH = 30.0f;
constexpr float kPad = 16.0f;
constexpr float kLineH = 22.0f;
constexpr float kSectionGap = 10.0f;
constexpr float kBtnH = 28.0f;
constexpr float kBtnW = 190.0f;
constexpr float kBtnGap = 8.0f;

} // namespace

bool ReadinessWindow::open(const ui::Palette& palette, const ui::Fonts& fonts) {
    if (window_) return true;
    window_ = SDL_CreateWindow("Glitch IDE - готовность", width_, height_,
                               SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window_) return false;
    SDL_SetWindowMinimumSize(window_, 680, 420);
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

void ReadinessWindow::close() {
    if (renderer_) SDL_DestroyRenderer(renderer_);
    if (window_) SDL_DestroyWindow(window_);
    renderer_ = nullptr;
    window_ = nullptr;
}

void ReadinessWindow::handle_event(const SDL_Event& raw) {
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
        case SDL_EVENT_KEY_DOWN:
            if (e.key.key == SDLK_ESCAPE) close_requested_ = true;
            break;
        default:
            break;
    }
}

bool ReadinessWindow::save_screenshot(const std::string& path) {
    if (!renderer_) return false;
    SDL_Surface* pixels = SDL_RenderReadPixels(renderer_, nullptr);
    if (!pixels) return false;
    const bool ok = SDL_SaveBMP(pixels, path.c_str());
    SDL_DestroySurface(pixels);
    return ok;
}

void ReadinessWindow::frame() {
    if (!window_) return;
    SDL_GetRenderOutputSize(renderer_, &width_, &height_);
    ctx_.screen_h = static_cast<float>(height_);
    SDL_SetRenderDrawColor(renderer_, ctx_.palette.window_bg.r, ctx_.palette.window_bg.g,
                           ctx_.palette.window_bg.b, 255);
    SDL_RenderClear(renderer_);
    ui::begin_frame(ctx_);
    draw_header();
    draw_body();
    draw_status();
    ui::end_frame(ctx_);
    SDL_RenderPresent(renderer_);
    ctx_.input.pressed = false;
    ctx_.input.released = false;
}

void ReadinessWindow::draw_header() {
    const float w = static_cast<float>(width_);
    ui::fill_rect(ctx_, ui::Rect{0, 0, w, kHeaderH}, ctx_.palette.panel_bg);
    std::string title = "Проверка готовности";
    if (!state_.target_name.empty()) title += " — " + state_.target_name;
    ui::draw_text(ctx_, fonts_.bold, title, kPad, 10.0f, ctx_.palette.text);
    std::string sub;
    if (state_.has_project) {
        sub = "Проект: " + (state_.project_name.empty() ? std::string("(без имени)") : state_.project_name);
        if (!state_.project_target.empty()) sub += "  цель: " + state_.project_target;
    } else {
        sub = "Проект не открыт (показана выбранная цель)";
    }
    ui::draw_text(ctx_, fonts_.regular, sub, kPad, 30.0f, ctx_.palette.text_dim);

    const ui::Rect refresh{w - kPad - 120.0f, 11.0f, 120.0f, 30.0f};
    if (ui::button(ctx_, "ready_refresh", refresh, "Обновить") && on_refresh_) on_refresh_();
    const ui::Rect settings{w - kPad - 120.0f - kBtnGap - 120.0f, 11.0f, 120.0f, 30.0f};
    if (ui::button(ctx_, "ready_settings", settings, "Настройки") && on_open_settings_) on_open_settings_();
}

void ReadinessWindow::draw_body() {
    const float bottom = static_cast<float>(height_) - kStatusH - 8.0f;
    float y = kHeaderH + 10.0f;
    const float x = kPad;
    const float value_x = x + 170.0f;
    const SDL_Color ok{90, 190, 110, 255};
    const SDL_Color bad{220, 90, 90, 255};
    const SDL_Color dim = ctx_.palette.text_dim;

    auto section = [&](const std::string& name) {
        if (y > bottom) return;
        ui::draw_text(ctx_, fonts_.bold, name, x, y, ctx_.palette.accent);
        y += kLineH + 2.0f;
    };
    auto line = [&](const std::string& label, const std::string& value, SDL_Color color) {
        if (y > bottom) return;
        ui::draw_text(ctx_, fonts_.regular, label, x, y, dim);
        ui::draw_text(ctx_, fonts_.mono, value, value_x, y, color);
        y += kLineH;
    };
    auto note = [&](const std::string& text, SDL_Color color) {
        if (y > bottom) return;
        ui::draw_text(ctx_, fonts_.regular, text, x, y, color);
        y += kLineH;
    };

    // SDK
    section("SDK");
    if (!state_.sdk_required) {
        line("Статус:", "не требуется для этой цели", ok);
    } else {
        line("Статус:", state_.sdk_ok ? "найден" : "не найден", state_.sdk_ok ? ok : bad);
        line("Путь:", state_.sdk_path.empty() ? "(не задан)" : state_.sdk_path, state_.sdk_path.empty() ? dim : ctx_.palette.text);
        if (!state_.sdk_reason.empty()) line("Причина:", state_.sdk_reason, state_.sdk_ok ? dim : bad);
    }
    {
        const float by = y;
        const ui::Rect b1{x, by, kBtnW, kBtnH};
        const ui::Rect b2{x + kBtnW + kBtnGap, by, kBtnW, kBtnH};
        const bool can = !state_.target_name.empty();
        if (ui::button(ctx_, "ready_fetch_sdk", b1, "Скачать SDK", can) && on_fetch_sdk_) on_fetch_sdk_();
        if (ui::button(ctx_, "ready_choose_sdk", b2, "Выбрать папку SDK", can) && on_choose_sdk_) on_choose_sdk_();
        y = by + kBtnH + kSectionGap;
    }

    // Compiler
    section("Компилятор");
    line("Программа:", state_.compiler_name.empty() ? "(не задано)" : state_.compiler_name, ctx_.palette.text);
    line("Статус:", state_.compiler_ok ? "найден" : "не найден", state_.compiler_ok ? ok : bad);
    line("Версия:", state_.compiler_version.empty() ? (state_.compiler_ok ? "(неизвестно)" : "—") : state_.compiler_version,
         state_.compiler_ok ? ctx_.palette.text : dim);
    line("Путь:", state_.compiler_dir.empty() ? "(из PATH / не задан)" : state_.compiler_dir,
         state_.compiler_dir.empty() ? dim : ctx_.palette.text);
    {
        const float by = y;
        const ui::Rect b1{x, by, kBtnW, kBtnH};
        const bool can = !state_.target_name.empty() && state_.compiler_download;
        if (ui::button(ctx_, "ready_dl_toolchain", b1, "Скачать компилятор", can) && on_download_toolchain_) on_download_toolchain_();
        if (!state_.compiler_download) {
            ui::draw_text(ctx_, fonts_.regular, "для этой ОС/цели нет скачиваемого архива", x + kBtnW + kBtnGap, by + 5.0f, dim);
        }
        y = by + kBtnH + kSectionGap;
    }

    // Flash tools
    section("Инструменты прошивки");
    if (state_.backends.empty()) {
        note("нет данных о бэкендах для этой цели", dim);
    } else {
        for (const auto& b : state_.backends) {
            if (y > bottom) break;
            std::string status = b.found ? "найден" : "не найден";
            if (b.builtin) status = "встроен";
            std::string text = b.backend + "  ->  " + b.tool + "  :  " + status;
            if (!b.path.empty()) text += "  (" + b.path + ")";
            const SDL_Color color = b.found ? ok : bad;
            ui::draw_text(ctx_, fonts_.mono, text, x, y, color);
            y += kLineH;
        }
    }
    {
        const float by = y;
        const ui::Rect b1{x, by, kBtnW, kBtnH};
        if (ui::button(ctx_, "ready_install_tools", b1, "Установить инструменты") && on_install_tools_) on_install_tools_();
        y = by + kBtnH + kSectionGap;
    }

    // Connection
    section("Подключение");
    line("Бэкенд:", state_.selected_backend.empty() ? "(по умолчанию)" : state_.selected_backend, ctx_.palette.text);
    line("Порт:", state_.selected_port.empty() ? "(не выбран)" : state_.selected_port,
         state_.selected_port.empty() ? dim : ctx_.palette.text);
    line("Серийный номер:", state_.selected_probe_serial.empty() ? "(не выбран)" : state_.selected_probe_serial,
         state_.selected_probe_serial.empty() ? dim : ctx_.palette.text);
    line("Найдено:", "программаторов " + std::to_string(state_.programmer_count) +
                         ", портов " + std::to_string(state_.port_count),
         (state_.programmer_count + state_.port_count > 0) ? ctx_.palette.text : dim);
    note("Отсутствие платы/порта не блокирует сборку.", dim);
    {
        const float by = y;
        const ui::Rect b1{x, by, kBtnW, kBtnH};
        const ui::Rect b2{x + kBtnW + kBtnGap, by, kBtnW, kBtnH};
        if (ui::button(ctx_, "ready_scan", b1, "Найти программаторы") && on_scan_probes_) on_scan_probes_();
        if (ui::button(ctx_, "ready_monitor", b2, "Монитор порта") && on_open_monitor_) on_open_monitor_();
        y = by + kBtnH + kSectionGap;
    }
}

void ReadinessWindow::draw_status() {
    const float w = static_cast<float>(width_);
    const float y = static_cast<float>(height_) - kStatusH;
    ui::fill_rect(ctx_, ui::Rect{0, y, w, kStatusH}, ctx_.palette.panel_bg);
    std::string text;
    SDL_Color color;
    if (state_.blockers.empty()) {
        text = "Готово к сборке";
        color = SDL_Color{90, 190, 110, 255};
    } else {
        text = "Не готово: ";
        for (std::size_t i = 0; i < state_.blockers.size(); ++i) {
            if (i) text += ", ";
            text += state_.blockers[i];
        }
        color = SDL_Color{220, 90, 90, 255};
    }
    // Hardware note is already in body; keep status about build readiness.
    ui::draw_text(ctx_, fonts_.bold, text, kPad, y + 6.0f, color);
}

} // namespace ide
