#include "settings_window.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

#include "toolchain.hpp"

namespace ide {

namespace {

constexpr float kNavW = 200.0f;
constexpr float kFooterH = 60.0f;
constexpr float kLabelW = 260.0f;
constexpr float kContentX = kNavW + 24.0f;
constexpr float kContentY = 60.0f;

const char* const kSections[] = {"Компилятор", "Сборка", "Прошивка", "SDK", "Интерфейс"};

const std::vector<std::string>& opt_items() {
    static const std::vector<std::string> items = {"по умолчанию цели", "-O0", "-O1", "-O2", "-O3", "-Os", "-Og"};
    return items;
}

const std::vector<std::string>& opt_values() {
    static const std::vector<std::string> values = {"", "-O0", "-O1", "-O2", "-O3", "-Os", "-Og"};
    return values;
}

const std::vector<std::string>& std_items() {
    static const std::vector<std::string> items = {"по умолчанию цели", "gnu99", "gnu11", "gnu17", "c11", "c17"};
    return items;
}

const std::vector<std::string>& std_values() {
    static const std::vector<std::string> values = {"", "gnu99", "gnu11", "gnu17", "c11", "c17"};
    return values;
}

bool starts_with(const std::string& s, const std::string& p) {
    return s.rfind(p, 0) == 0;
}

} // namespace

bool SettingsWindow::open(const ui::Palette& palette, const ui::Fonts& fonts) {
    if (window_) return true;
    window_ = SDL_CreateWindow("Glitch IDE - настройки", width_, height_,
                               SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window_) return false;
    SDL_SetWindowMinimumSize(window_, 700, 480);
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
    focus_key_.clear();
    return true;
}

void SettingsWindow::close() {
    focus_key_.clear();
    if (renderer_) SDL_DestroyRenderer(renderer_);
    if (window_) SDL_DestroyWindow(window_);
    renderer_ = nullptr;
    window_ = nullptr;
}

void SettingsWindow::select_section(int section) {
    if (section_ != section) {
        commit_focus();
        scroll_ = content_h_ = 0;
        drag_y_ = -1;
        thumb_ = {};
        ctx_.open_popup.clear();
    }
    section_ = std::clamp(section, 0, 4);
}

void SettingsWindow::set_values(const Values& values) {
    focus_key_.clear();
    values_ = values;
}

void SettingsWindow::set_value(const std::string& key, const std::string& value) {
    values_[key] = value;
    if (focus_key_ == key) {
        focus_buf_ = code::Buffer();
        focus_buf_.load(value);
        focus_buf_.set_caret(code::Pos{0, static_cast<int>(value.size())}, false);
    }
}

std::string SettingsWindow::value_of(const std::string& key) const {
    const auto it = values_.find(key);
    return it == values_.end() ? std::string() : it->second;
}

std::string SettingsWindow::value(const std::string& key) const {
    if (focus_key_ == key) return focus_buf_.text();
    return value_of(key);
}

SettingsWindow::Values SettingsWindow::draft() {
    sync_focus_value();
    return values_;
}

bool SettingsWindow::widget(const std::string& id, ui::Rect& out) const {
    const auto it = rects_.find(id);
    if (it == rects_.end()) return false;
    out = it->second;
    return true;
}

void SettingsWindow::emit(const std::string& action, const std::string& arg) {
    if (action_) action_(action, arg);
}

void SettingsWindow::register_hit(const std::string& id, const ui::Rect& r) {
    auto hit = r;
    hit.h = std::min(hit.h, height_ - kFooterH - hit.y);
    if (hit.h > 0) hits_.push_back(Hit{hit, id});
    rects_[id] = r;
}

void SettingsWindow::focus(const std::string& key) {
    if (focus_key_ == key) return;
    commit_focus();
    focus_key_ = key;
    focus_buf_ = code::Buffer();
    const std::string text = value_of(key);
    focus_buf_.load(text);
    focus_buf_.set_caret(code::Pos{0, static_cast<int>(text.size())}, false);
}

void SettingsWindow::sync_focus_value() {
    if (!focus_key_.empty()) values_[focus_key_] = focus_buf_.text();
}

void SettingsWindow::commit_focus() {
    sync_focus_value();
    focus_key_.clear();
}

void SettingsWindow::insert_text(const char* text) {
    std::string clean;
    for (const char* p = text; *p; ++p) {
        if (*p != '\n' && *p != '\r') clean += *p;
    }
    focus_buf_.insert(clean);
    sync_focus_value();
}

void SettingsWindow::edit_key(SDL_Keycode key, SDL_Keymod mod) {
    const bool shift = (mod & SDL_KMOD_SHIFT) != 0;
    const bool ctrl = (mod & SDL_KMOD_CTRL) != 0;
    switch (key) {
        case SDLK_BACKSPACE: focus_buf_.backspace(); break;
        case SDLK_DELETE: focus_buf_.delete_forward(); break;
        case SDLK_LEFT: focus_buf_.move(code::Buffer::Move::Left, shift, 1); break;
        case SDLK_RIGHT: focus_buf_.move(code::Buffer::Move::Right, shift, 1); break;
        case SDLK_HOME: focus_buf_.move(code::Buffer::Move::LineStart, shift, 1); break;
        case SDLK_END: focus_buf_.move(code::Buffer::Move::LineEnd, shift, 1); break;
        case SDLK_A:
            if (!ctrl) return;
            focus_buf_.select_all();
            break;
        case SDLK_C:
            if (!ctrl) return;
            SDL_SetClipboardText(focus_buf_.selected_text().c_str());
            return;
        case SDLK_X:
            if (!ctrl) return;
            if (focus_buf_.has_selection() && SDL_SetClipboardText(focus_buf_.selected_text().c_str()))
                focus_buf_.backspace();
            break;
        case SDLK_V: {
            if (!ctrl) return;
            char* clip = SDL_GetClipboardText();
            if (clip) {
                insert_text(clip);
                SDL_free(clip);
            }
            return;
        }
        case SDLK_RETURN:
        case SDLK_ESCAPE:
            commit_focus();
            return;
        default:
            return;
    }
    sync_focus_value();
}

void SettingsWindow::handle_hit(const std::string& id) {
    if (starts_with(id, "nav:")) {
        select_section(std::atoi(id.c_str() + 4));
    } else if (starts_with(id, "field:")) {
        focus(id.substr(6));
    } else if (starts_with(id, "check:")) {
        const std::string key = id.substr(6);
        values_[key] = value_of(key) == "1" ? "0" : "1";
    }
}

void SettingsWindow::scroll_to(float offset) {
    scroll_ = std::clamp(offset, 0.f, std::max(0.f, content_h_ - (height_ - kFooterH)));
}

void SettingsWindow::handle_event(const SDL_Event& raw) {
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
            if (drag_y_ >= 0) {
                const float view = height_ - kFooterH;
                scroll_to((e.motion.y - drag_y_) * (content_h_ - view) / std::max(1.f, view - thumb_.h));
            }
            ctx_.input.mouse_x = e.motion.x;
            ctx_.input.mouse_y = e.motion.y;
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            if (ctx_.open_popup.empty())
                scroll_to(scroll_ - e.wheel.y * (e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -54.f : 54.f));
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN: {
            if (e.button.button != SDL_BUTTON_LEFT) break;
            ctx_.input.mouse_x = e.button.x;
            ctx_.input.mouse_y = e.button.y;
            if (thumb_.h > 0 && e.button.x >= width_ - 14 && e.button.y < height_ - kFooterH) {
                if (e.button.y >= thumb_.y && e.button.y < thumb_.y + thumb_.h)
                    drag_y_ = e.button.y - thumb_.y;
                else scroll_to(scroll_ + (e.button.y < thumb_.y ? -1 : 1) * (height_ - kFooterH - 32));
                break;
            }
            ctx_.input.down = true;
            ctx_.input.pressed = true;
            for (const Hit& hit : hits_) {
                if (ui::contains(hit.rect, e.button.x, e.button.y)) {
                    handle_hit(hit.id);
                    return;
                }
            }
            commit_focus();
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.button != SDL_BUTTON_LEFT) break;
            ctx_.input.mouse_x = e.button.x;
            ctx_.input.mouse_y = e.button.y;
            drag_y_ = -1;
            ctx_.input.down = false;
            ctx_.input.released = true;
            break;
        case SDL_EVENT_TEXT_INPUT:
            if (!focus_key_.empty()) insert_text(e.text.text);
            break;
        case SDL_EVENT_KEY_DOWN:
            if (e.key.key == SDLK_PAGEUP || e.key.key == SDLK_PAGEDOWN)
                scroll_to(scroll_ + (e.key.key == SDLK_PAGEUP ? -1 : 1) * (height_ - kFooterH - 32));
            else if (!focus_key_.empty()) edit_key(e.key.key, static_cast<SDL_Keymod>(e.key.mod));
            break;
        default:
            break;
    }
}

void SettingsWindow::set_clip(const ui::Rect& r) {
    SDL_Rect c{static_cast<int>(r.x), static_cast<int>(r.y), static_cast<int>(r.w), static_cast<int>(r.h)};
    SDL_SetRenderClipRect(renderer_, &c);
}

void SettingsWindow::clear_clip() {
    SDL_SetRenderClipRect(renderer_, nullptr);
}

void SettingsWindow::text_line(float x, float& y, const std::string& text, SDL_Color color, bool bold) {
    ui::draw_text(ctx_, bold ? fonts_.bold : fonts_.regular, text, x, y, color);
    y += 24.0f;
}

void SettingsWindow::draw_field(const ui::Rect& r, const std::string& key, const std::string& placeholder) {
    const bool focused = key == focus_key_;
    const std::string text = focused ? focus_buf_.text() : value_of(key);
    ui::fill_rect(ctx_, r, ctx_.palette.button_bg);
    ui::stroke_rect(ctx_, r, focused ? ctx_.palette.accent : ctx_.palette.panel_border);
    SDL_Rect outer{}, inner{int(r.x),int(r.y),int(r.w),int(r.h)}, clipped{};
    SDL_GetRenderClipRect(renderer_, &outer);
    if (!SDL_GetRectIntersection(&outer, &inner, &clipped)) return;
    SDL_SetRenderClipRect(renderer_, &clipped);
    const float ty = r.y + (r.h - ui::text_height(fonts_.regular)) / 2.0f;
    if (text.empty() && !focused) {
        ui::draw_text(ctx_, fonts_.regular, placeholder, r.x + 8.0f, ty, ctx_.palette.text_dim);
    } else {
        ui::draw_text(ctx_, fonts_.regular, text, r.x + 8.0f, ty, ctx_.palette.text);
    }
    if (focused && (SDL_GetTicks() / 500) % 2 == 0) {
        const std::string before = focus_buf_.line(0).substr(0, static_cast<std::size_t>(focus_buf_.caret().col));
        const float cx = r.x + 8.0f + ui::text_width(fonts_.regular, before);
        ui::fill_rect(ctx_, ui::Rect{cx, r.y + 4.0f, 2.0f, r.h - 8.0f}, ctx_.palette.text);
    }
    SDL_SetRenderClipRect(renderer_, &outer);
}

void SettingsWindow::field_row(float x, float& y, const std::string& key, const std::string& label, float field_w,
                               const std::string& placeholder) {
    ui::draw_text(ctx_, fonts_.regular, label, x, y + 6.0f, ctx_.palette.text);
    const ui::Rect r{x + kLabelW, y, std::min(field_w, width_ - x - kLabelW - 20), 28.0f};
    draw_field(r, key, placeholder);
    register_hit("field:" + key, r);
    y += 40.0f;
}

void SettingsWindow::check_row(float x, float& y, const std::string& key, const std::string& label) {
    const ui::Rect box{x, y + 4.0f, 18.0f, 18.0f};
    const bool on = value_of(key) == "1";
    ui::fill_rect(ctx_, box, ctx_.palette.button_bg);
    ui::stroke_rect(ctx_, box, ctx_.palette.panel_border);
    if (on) ui::fill_rect(ctx_, ui::Rect{box.x + 4.0f, box.y + 4.0f, 10.0f, 10.0f}, ctx_.palette.accent);
    ui::draw_text(ctx_, fonts_.regular, label, x + 28.0f, y + 4.0f, ctx_.palette.text);
    const ui::Rect hit{x, y, 36.0f + ui::text_width(fonts_.regular, label), 26.0f};
    register_hit("check:" + key, hit);
    y += 34.0f;
}

void SettingsWindow::dropdown_row(float x, float& y, const std::string& key, const std::string& label,
                                  const std::vector<std::string>& items, const std::vector<std::string>& values) {
    ui::draw_text(ctx_, fonts_.regular, label, x, y + 6.0f, ctx_.palette.text);
    const std::string current = value_of(key);
    int index = 0;
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (values[i] == current) index = static_cast<int>(i);
    }
    const ui::Rect r{x + kLabelW, y, std::min(280.f, width_ - x - kLabelW - 20), 28.0f};
    const int picked = ui::dropdown(ctx_, ("dd:" + key).c_str(), r, items, index);
    if (picked >= 0 && picked < static_cast<int>(values.size())) values_[key] = values[static_cast<std::size_t>(picked)];
    rects_["dd:" + key] = r;
    y += 40.0f;
}

void SettingsWindow::button_at(const ui::Rect& r, const std::string& id, const std::string& label,
                               const std::string& action, const std::string& arg, bool enabled) {
    rects_[id] = r;
    if (ui::button(ctx_, id.c_str(), r, label.c_str(), enabled)) emit(action, arg);
}

void SettingsWindow::draw_nav() {
    const float h = static_cast<float>(height_);
    ui::fill_rect(ctx_, ui::Rect{0, 0, kNavW, h}, ctx_.palette.panel_bg);
    ui::fill_rect(ctx_, ui::Rect{kNavW - 1.0f, 0, 1.0f, h}, ctx_.palette.panel_border);
    ui::draw_text(ctx_, fonts_.bold, "Настройки", 18.0f, 18.0f, ctx_.palette.text);
    for (int i = 0; i < 5; ++i) {
        const ui::Rect r{8.0f, 56.0f + i * 36.0f, kNavW - 16.0f, 32.0f};
        const bool active = section_ == i;
        if (active) ui::fill_rect(ctx_, r, ctx_.palette.button_active);
        else if (ui::contains(r, ctx_.input.mouse_x, ctx_.input.mouse_y)) ui::fill_rect(ctx_, r, ctx_.palette.button_hover);
        ui::draw_text(ctx_, fonts_.regular, kSections[i], r.x + 12.0f, r.y + 7.0f,
                      active ? ctx_.palette.accent : ctx_.palette.text);
        register_hit("nav:" + std::to_string(i), r);
    }
}

void SettingsWindow::draw_footer() {
    const float w = static_cast<float>(width_);
    const float h = static_cast<float>(height_);
    ui::fill_rect(ctx_, ui::Rect{kNavW, h - kFooterH, w - kNavW, kFooterH}, ctx_.palette.panel_bg);
    ui::fill_rect(ctx_, ui::Rect{kNavW, h - kFooterH, w - kNavW, 1.0f}, ctx_.palette.panel_border);
    const float y = h - kFooterH + 14.0f;
    button_at(ui::Rect{w - 3 * 130.0f, y, 120.0f, 32.0f}, "btn:close", "Закрыть", "close", "");
    button_at(ui::Rect{w - 2 * 130.0f, y, 120.0f, 32.0f}, "btn:cancel", "Отмена", "cancel", "");
    button_at(ui::Rect{w - 130.0f, y, 120.0f, 32.0f}, "btn:apply", "Применить", "apply", "");
    ui::draw_text(ctx_, fonts_.regular, "Изменения вступают", 18.0f, h - 74.0f, ctx_.palette.text_dim);
    ui::draw_text(ctx_, fonts_.regular, "в силу после", 18.0f, h - 52.0f, ctx_.palette.text_dim);
    ui::draw_text(ctx_, fonts_.regular, "«Применить».", 18.0f, h - 30.0f, ctx_.palette.text_dim);
}

void SettingsWindow::draw_compiler() {
    const float x = kContentX;
    float y = kContentY - scroll_;
    std::vector<std::string> seen;
    for (const TargetInfo& t : targets_) {
        const std::string id = toolchain::prefix_id(t.prefix);
        if (std::find(seen.begin(), seen.end(), id) != seen.end()) continue;
        seen.push_back(id);

        std::string names;
        for (const TargetInfo& other : targets_) {
            if (toolchain::prefix_id(other.prefix) != id) continue;
            names += (names.empty() ? "" : ", ") + other.name;
        }
        text_line(x, y, "Компилятор " + toolchain::tool_name(t.prefix, "gcc"), ctx_.palette.text, true);
        text_line(x, y, "Для целей: " + names, ctx_.palette.text_dim);
        y += 6.0f;
        field_row(x, y, "toolchain." + id + ".dir", "Папка с компилятором", 340.0f, "пусто: искать в PATH");
        button_at(ui::Rect{x, y - 6.0f, 120.0f, 28.0f}, "btn:choose:" + t.name, "Выбрать...", "choose_toolchain", t.name);
        button_at(ui::Rect{x + 128.0f, y - 6.0f, 130.0f, 28.0f}, "btn:find:" + t.name, "Найти в PATH", "find_toolchain", t.name);
        button_at(ui::Rect{x + 266.0f, y - 6.0f, 150.0f, 28.0f}, "btn:download:" + t.name, "Скачать компилятор",
                  "download_toolchain", t.name, t.can_download);
        y += 30.0f;
        if (t.toolchain_ok) {
            text_line(x, y, "Найден: " + t.toolchain_version, SDL_Color{60, 170, 90, 255});
        } else {
            text_line(x, y, "Не найден. Укажите папку, найдите в PATH или скачайте компилятор.",
                      SDL_Color{220, 90, 90, 255});
        }
        y += 22.0f;
    }
    if (seen.empty()) text_line(x, y, "В targets/ нет целей.", ctx_.palette.text_dim);
    content_h_ = y + scroll_ + 16;
}

void SettingsWindow::draw_build() {
    const float x = kContentX;
    float y = kContentY - scroll_;
    dropdown_row(x, y, "build.opt", "Оптимизация", opt_items(), opt_values());
    dropdown_row(x, y, "build.std", "Стандарт C", std_items(), std_values());
    check_row(x, y, "build.debug", "Отладочная информация (-g)");
    check_row(x, y, "build.wextra", "Дополнительные предупреждения (-Wextra)");
    check_row(x, y, "build.save_before", "Сохранять файлы перед сборкой");
    y += 6.0f;
    field_row(x, y, "build.cflags", "Флаги компилятора", 340.0f, "например -DDEBUG=1");
    field_row(x, y, "build.ldflags", "Флаги компоновщика", 340.0f, "например -Wl,--defsym=X=0");
    y += 6.0f;
    text_line(x, y, "Флаги идут после флагов цели, поэтому при конфликте действуют они.", ctx_.palette.text_dim);
    text_line(x, y, "«по умолчанию цели» — значение из targets/*.json.", ctx_.palette.text_dim);
    content_h_ = y + scroll_ + 16;
}

void SettingsWindow::draw_flash() {
    const float x = kContentX;
    float y = kContentY - scroll_;
    static const std::vector<std::string> backend_items = {"автоматически", "openocd", "jlink", "avrdude",
                                                           "ESP32 (встроенный)", "esptool (Python)", "dfu"};
    static const std::vector<std::string> backend_values = {"", "openocd", "jlink", "avrdude", "esp", "esptool", "dfu"};
    dropdown_row(x, y, "flash.backend", "Программатор/бэкенд", backend_items, backend_values);
    const float port_y = y;
    const float port_w = std::min(220.f, width_ - x - kLabelW - 162);
    field_row(x, y, "flash.port", "Порт (serial/COM)", port_w, "например /dev/ttyACM0");
    button_at(ui::Rect{x + kLabelW + port_w + 12, port_y, 130.0f, 28.0f}, "btn:scan_ports", "Найти порты", "scan_ports", "");
    field_row(x, y, "flash.baud", "Скорость, бод", 120.0f, "по умолчанию");
    field_row(x, y, "flash.timeout_s", "Таймаут прошивки, с", 120.0f, "120; 0 — без лимита");
    field_row(x, y, "flash.programmer", "AVR-программатор", 200.0f, "например usbasp, arduino");
    check_row(x, y, "flash.verify", "Проверять после записи (verify)");
    check_row(x, y, "flash.reset", "Сброс и запуск после прошивки");
    check_row(x, y, "flash.erase", "Стереть чип перед прошивкой");
    check_row(x, y, "flash.open_monitor", "Открыть монитор порта после прошивки");
    y += 6.0f;
    text_line(x, y, "«автоматически» выбирает бэкенд по описанию цели:", ctx_.palette.text_dim);
    text_line(x, y, "AVR → avrdude, ESP32 → встроенный загрузчик, DFU → dfu-util, ARM → openocd или J-Link.", ctx_.palette.text_dim);
    text_line(x, y, "esptool нужен только как запасной вариант: это внешний Python-инструмент.", ctx_.palette.text_dim);
    text_line(x, y, "Программаторы и порты: меню «Проект» → «Найти программаторы».", ctx_.palette.text_dim);
    content_h_ = y + scroll_ + 16;
}

void SettingsWindow::draw_sdk() {
    const float x = kContentX;
    float y = kContentY - scroll_;
    for (const TargetInfo& t : targets_) {
        text_line(x, y, t.name, ctx_.palette.text, true);
        if (!t.sdk_required) {
            text_line(x, y, "SDK не требуется (достаточно компилятора).", SDL_Color{60, 170, 90, 255});
        } else if (t.sdk_ok) {
            text_line(x, y, "SDK найден: " + t.sdk_path, SDL_Color{60, 170, 90, 255});
        } else if (t.sdk_path.empty()) {
            text_line(x, y, "SDK не загружен. Сборка предложит его загрузить.", SDL_Color{220, 90, 90, 255});
        } else {
            text_line(x, y, "SDK не найден по пути: " + t.sdk_path, SDL_Color{220, 90, 90, 255});
        }
        button_at(ui::Rect{x, y + 2.0f, 150.0f, 28.0f}, "btn:fetch:" + t.name, "Загрузить SDK", "fetch_sdk", t.name, t.sdk_required);
        button_at(ui::Rect{x + 160.0f, y + 2.0f, 180.0f, 28.0f}, "btn:sdkdir:" + t.name, "Выбрать папку...", "choose_sdk", t.name, t.sdk_required);
        y += 46.0f;
    }
    if (targets_.empty()) text_line(x, y, "В targets/ нет целей.", ctx_.palette.text_dim);
    content_h_ = y + scroll_ + 16;
}

void SettingsWindow::draw_interface() {
    const float x = kContentX;
    float y = kContentY - scroll_;
    check_row(x, y, "ui.light", "Светлая тема");
    check_row(x, y, "ui.open_last", "Открывать последний проект при запуске");
    field_row(x, y, "ui.console_lines", "Строк в панели вывода", 120.0f, "4000");
    y += 10.0f;
    text_line(x, y, "Папка данных: " + info_, ctx_.palette.text_dim);
    text_line(x, y, "Загруженные SDK и компиляторы хранятся в папке данных, если не указано иное.",
              ctx_.palette.text_dim);
    content_h_ = y + scroll_ + 16;
}

void SettingsWindow::draw_section() {
    const float w = static_cast<float>(width_);
    const float h = static_cast<float>(height_);
    ui::fill_rect(ctx_, ui::Rect{kNavW, 0, w - kNavW, h - kFooterH}, ctx_.palette.panel_bg);
    const float view = h - kFooterH;
    scroll_to(scroll_);
    const auto mouse_y = ctx_.input.mouse_y;
    if (mouse_y >= view || drag_y_ >= 0) ctx_.input.mouse_y = -100000;
    set_clip({kContentX - 8, 0, w - kContentX - 8, view});
    switch (section_) {
        case 0: draw_compiler(); break;
        case 1: draw_build(); break;
        case 2: draw_flash(); break;
        case 3: draw_sdk(); break;
        default: draw_interface(); break;
    }
    clear_clip();
    ctx_.input.mouse_y = mouse_y;
    scroll_to(scroll_);
    thumb_ = {};
    if (content_h_ > view) {
        const float size = std::max(32.f, view * view / content_h_);
        thumb_ = {w - 12, scroll_ * (view-size) / (content_h_-view), 8, size};
        ui::fill_rect(ctx_, {w-14,0,14,view}, ctx_.palette.window_bg);
        ui::fill_rounded_rect(ctx_, thumb_, 4, drag_y_ >= 0 ? ctx_.palette.accent : ctx_.palette.text_dim);
    }
}

void SettingsWindow::frame() {
    if (!window_) return;
    SDL_GetRenderOutputSize(renderer_, &width_, &height_);
    ctx_.screen_h = static_cast<float>(height_);
    SDL_SetRenderDrawColor(renderer_, ctx_.palette.window_bg.r, ctx_.palette.window_bg.g,
                           ctx_.palette.window_bg.b, 255);
    SDL_RenderClear(renderer_);
    ui::begin_frame(ctx_);
    hits_.clear();
    rects_.clear();
    draw_section();
    draw_nav();
    draw_footer();
    ui::end_frame(ctx_);
    SDL_RenderPresent(renderer_);
    ctx_.input.pressed = false;
    ctx_.input.released = false;
}

bool SettingsWindow::save_screenshot(const std::string& path) {
    if (!renderer_) return false;
    SDL_Surface* pixels = SDL_RenderReadPixels(renderer_, nullptr);
    if (!pixels) return false;
    const bool ok = SDL_SaveBMP(pixels, path.c_str());
    SDL_DestroySurface(pixels);
    return ok;
}

} // namespace ide
