#include "pinout_window.hpp"

#include <algorithm>
#include <cctype>

namespace ide {

namespace {

constexpr float kHeaderH = 52.0f;
constexpr float kStatusH = 30.0f;
constexpr float kPad = 14.0f;
constexpr float kRowH = 28.0f;
constexpr float kLeftW = 260.0f;

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

void pop_utf8(std::string& s) {
    if (s.empty()) return;
    std::size_t cut = s.size() - 1;
    while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) --cut;
    s.erase(cut);
}

const target::Pin* find_def(const target::Target& t, const std::string& name) {
    for (const target::Pin& p : t.pins) {
        if (lower(p.name) == lower(name)) return &p;
    }
    return nullptr;
}

} // namespace

bool PinoutWindow::open(const ui::Palette& palette, const ui::Fonts& fonts) {
    if (window_) return true;
    window_ = SDL_CreateWindow("Glitch IDE - Пины", width_, height_,
                               SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window_) return false;
    SDL_SetWindowMinimumSize(window_, 760, 420);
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

void PinoutWindow::close() {
    if (renderer_) SDL_DestroyRenderer(renderer_);
    if (window_) SDL_DestroyWindow(window_);
    renderer_ = nullptr;
    window_ = nullptr;
    editing_label_ = false;
}

void PinoutWindow::set_data(const target::Target& target, pinout::Pinout pinout) {
    target_ = target;
    pinout_ = std::move(pinout);
    revealed_ = -1;
    detail_scroll_ = scroll_ = 0;
    if (pinout_.target.empty()) pinout_.target = target_.name;
    // Ensure there is an assignment entry for every target pin (convenient MVP UX).
    std::vector<pinout::PinAssignment> merged;
    for (const target::Pin& p : target_.pins) {
        pinout::PinAssignment a;
        a.pin = p.name;
        for (const auto& ex : pinout_.pins) {
            if (lower(ex.pin) == lower(p.name)) { a = ex; a.pin = p.name; break; }
        }
        merged.push_back(a);
    }
    // Keep unknown assignments too (so user sees them) at the end.
    for (const auto& ex : pinout_.pins) {
        if (!find_def(target_, ex.pin)) merged.push_back(ex);
    }
    pinout_.pins = std::move(merged);
    selected_ = 0;
    scroll_ = 0.0f;
    rebuild_status();
}

void PinoutWindow::ensure_selection() {
    if (pinout_.pins.empty()) { selected_ = 0; return; }
    if (selected_ < 0) selected_ = 0;
    if (selected_ >= static_cast<int>(pinout_.pins.size())) selected_ = static_cast<int>(pinout_.pins.size()) - 1;
}

pinout::PinAssignment* PinoutWindow::selected_assignment() {
    ensure_selection();
    if (pinout_.pins.empty()) return nullptr;
    return &pinout_.pins[static_cast<std::size_t>(selected_)];
}

const target::Pin* PinoutWindow::selected_def() const {
    if (pinout_.pins.empty() || selected_ < 0 || selected_ >= static_cast<int>(pinout_.pins.size())) return nullptr;
    return find_def(target_, pinout_.pins[static_cast<std::size_t>(selected_)].pin);
}

void PinoutWindow::rebuild_status() {
    const auto issues = pinout::validate(target_, pinout_);
    issues_text_ = pinout::format_issues(issues);
    if (issues.empty()) status_ = "Конфликтов нет";
    else status_ = "Конфликты: " + std::to_string(issues.size());
}

void PinoutWindow::cycle_function(int dir) {
    auto* a = selected_assignment();
    const target::Pin* def = selected_def();
    if (!a || !def || def->functions.empty()) return;
    int idx = -1;
    for (std::size_t i = 0; i < def->functions.size(); ++i) {
        if (lower(def->functions[i]) == lower(a->function)) { idx = static_cast<int>(i); break; }
    }
    if (idx < 0) idx = (dir > 0) ? -1 : 0;
    idx += dir;
    const int n = static_cast<int>(def->functions.size());
    if (idx < 0) idx = n - 1;
    if (idx >= n) idx = 0;
    a->function = def->functions[static_cast<std::size_t>(idx)];
    a->mode.clear();
    a->baud.clear();
    rebuild_status();
}

void PinoutWindow::cycle_mode() {
    auto* a = selected_assignment();
    if (!a) return;
    if (pinout::profile(target_) == pinout::Profile::VK035 &&
        (lower(a->function).rfind("uart",0)==0 || lower(a->function).rfind("can",0)==0)) return;
    static const char* modes[] = {"", "input", "output", "analog", "af"};
    int idx = 0;
    for (int i = 0; i < 5; ++i) if (lower(a->mode) == modes[i]) idx = i;
    idx = (idx + 1) % 5;
    if (idx == 2 && selected_def() && pinout::input_only(*selected_def())) ++idx;
    if (idx > 2 && pinout::profile(target_) == pinout::Profile::VK035) idx = 0;
    a->mode = modes[idx];
    if (lower(a->function).rfind("gpio_", 0) == 0) a->function.clear();
    rebuild_status();
}

void PinoutWindow::cycle_pull() {
    auto* a = selected_assignment();
    if (!a) return;
    if (pinout::profile(target_) == pinout::Profile::VK035 &&
        (lower(a->function).rfind("uart",0)==0 || lower(a->function).rfind("can",0)==0)) return;
    const auto* def = selected_def();
    if (def && pinout::input_only(*def) && def->index >= 34 &&
        (target_.name == "esp32" || target_.idf_target == "esp32")) {
        a->pull.clear();
        rebuild_status();
        return;
    }
    static const char* pulls[] = {"", "none", "up", "down"};
    int idx = 0;
    for (int i = 0; i < 4; ++i) if (lower(a->pull) == pulls[i]) idx = i;
    idx = (idx + 1) % 4;
    a->pull = pulls[idx];
    rebuild_status();
}

void PinoutWindow::handle_event(const SDL_Event& raw) {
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
            if (e.button.y < kHeaderH || e.button.y >= height_ - kStatusH) break;
            for (const Hit& h : rows_) {
                if (ui::contains(h.rect, e.button.x, e.button.y)) {
                    selected_ = static_cast<int>(h.index);
                    editing_label_ = false;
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
        case SDL_EVENT_MOUSE_WHEEL:
            if (ctx_.input.mouse_x < kLeftW) scroll_ -= e.wheel.y * 30.0f;
            else detail_scroll_ = std::clamp(detail_scroll_ - e.wheel.y * 38.0f, 0.0f, detail_limit_);
            break;
        case SDL_EVENT_TEXT_INPUT:
            if (editing_label_) {
                if (auto* a = selected_assignment()) a->label += e.text.text;
            }
            break;
        case SDL_EVENT_KEY_DOWN: {
            const SDL_Keycode k = e.key.key;
            if (k == SDLK_ESCAPE) { if (editing_label_) editing_label_ = false; else close_requested_ = true; break; }
            if (k == SDLK_DOWN) { selected_++; ensure_selection(); editing_label_ = false; break; }
            if (k == SDLK_UP) { selected_--; ensure_selection(); editing_label_ = false; break; }
            if (editing_label_) {
                if (k == SDLK_BACKSPACE) { if (auto* a = selected_assignment()) pop_utf8(a->label); }
                else if (k == SDLK_RETURN || k == SDLK_KP_ENTER) editing_label_ = false;
                break;
            }
            if (k == SDLK_DELETE) {
                if (auto* a = selected_assignment()) {
                    auto name = a->pin;
                    *a = {};
                    a->pin = name;
                    rebuild_status();
                }
            } else if (k == SDLK_RIGHT) cycle_function(+1);
            else if (k == SDLK_LEFT) cycle_function(-1);
            else if (k == SDLK_M) cycle_mode();
            else if (k == SDLK_P) cycle_pull();
            else if (k == SDLK_L) editing_label_ = true;
            else if (k == SDLK_S && (e.key.mod & SDL_KMOD_CTRL)) {
                if (save_) status_ = save_(pinout_);
            } else if (k == SDLK_G && (e.key.mod & SDL_KMOD_CTRL)) {
                if (generate_) status_ = generate_(pinout_);
            }
            break;
        }
        default:
            break;
    }
}

bool PinoutWindow::save_screenshot(const std::string& path) {
    if (!renderer_) return false;
    SDL_Surface* pixels = SDL_RenderReadPixels(renderer_, nullptr);
    if (!pixels) return false;
    const bool ok = SDL_SaveBMP(pixels, path.c_str());
    SDL_DestroySurface(pixels);
    return ok;
}

void PinoutWindow::frame() {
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

void PinoutWindow::draw_header() {
    const float w = static_cast<float>(width_);
    ui::fill_rect(ctx_, ui::Rect{0, 0, w, kHeaderH}, ctx_.palette.panel_bg);
    std::string title = "Пины: " + (target_.mcu.empty() ? target_.name : target_.mcu);
    ui::draw_text(ctx_, fonts_.bold, title, kPad, 16.0f, ctx_.palette.text);

    const ui::Rect bCheck{w - kPad - 110.0f, 11.0f, 110.0f, 30.0f};
    const ui::Rect bGen{bCheck.x - 8.0f - 130.0f, 11.0f, 130.0f, 30.0f};
    const ui::Rect bSave{bGen.x - 8.0f - 110.0f, 11.0f, 110.0f, 30.0f};
    if (ui::button(ctx_, "pin_save", bSave, "Сохранить")) {
        if (save_) status_ = save_(pinout_);
    }
    if (ui::button(ctx_, "pin_gen", bGen, "Сгенерировать")) {
        if (generate_) status_ = generate_(pinout_);
    }
    if (ui::button(ctx_, "pin_check", bCheck, "Проверить")) {
        rebuild_status();
        status_ = issues_text_.empty() ? "Проверка: конфликтов нет" : "Проверка: " + issues_text_;
    }
}

void PinoutWindow::draw_body() {
    rows_.clear();
    const float w = static_cast<float>(width_);
    const float h = static_cast<float>(height_);
    const float top = kHeaderH;
    const float bottom = h - kStatusH;
    const ui::Rect left{0, top, kLeftW, bottom - top};
    const ui::Rect right{kLeftW, top, w - kLeftW, bottom - top};
    ui::fill_rect(ctx_, left, ctx_.palette.panel_bg);
    ui::fill_rect(ctx_, ui::Rect{kLeftW - 1.0f, top, 1.0f, bottom - top}, ctx_.palette.panel_border);

    if (pinout_.pins.empty()) {
        ui::draw_text(ctx_, fonts_.regular, "У цели нет описания пинов.", kPad, top + 20.0f, ctx_.palette.text_dim);
        ui::draw_text(ctx_, fonts_.regular, "Или добавьте массив pins в JSON цели.", kPad, top + 68.0f, ctx_.palette.text_dim);
        return;
    }

    // Left list
    const float content_h = static_cast<float>(pinout_.pins.size()) * kRowH;
    const float view_h = bottom - top - 8.0f;
    const float max_scroll = std::max(0.0f, content_h - view_h);
    if (scroll_ < 0.0f) scroll_ = 0.0f;
    if (scroll_ > max_scroll) scroll_ = max_scroll;
    SDL_Rect clip{0, int(top), int(w), int(bottom - top)};
    SDL_SetRenderClipRect(renderer_, &clip);
    if (revealed_ != selected_) {
        revealed_ = selected_;
        const float sel_y = selected_ * kRowH;
        if (sel_y < scroll_) scroll_ = sel_y;
        if (sel_y + kRowH > scroll_ + view_h) scroll_ = sel_y + kRowH - view_h;
    }

    for (std::size_t i = 0; i < pinout_.pins.size(); ++i) {
        const float y = top + 4.0f + static_cast<float>(i) * kRowH - scroll_;
        if (y + kRowH < top || y > bottom) continue;
        const ui::Rect row{6.0f, y, kLeftW - 12.0f, kRowH - 2.0f};
        const bool sel = static_cast<int>(i) == selected_;
        if (sel) ui::fill_rect(ctx_, row, ctx_.palette.button_active);
        rows_.push_back(Hit{row, i});
        const auto& a = pinout_.pins[i];
        const SDL_Color name_col = sel ? ctx_.palette.text : ctx_.palette.text;
        ui::draw_text(ctx_, fonts_.mono, a.pin, row.x + 8.0f, row.y + 5.0f, name_col);
        std::string fn = a.function.empty() ? std::string("-") : a.function;
        const float fn_x = row.x + 84.0f;
        if (a.function.empty() && !a.mode.empty()) fn = a.mode;
        ui::draw_text(ctx_, fonts_.regular, fn, fn_x, row.y + 5.0f, sel ? ctx_.palette.text : ctx_.palette.text_dim);
    }

    // Right detail
    float x = right.x + kPad;
    float y = right.y + 14.0f - detail_scroll_;
    const bool clicked = ctx_.input.pressed && ctx_.input.mouse_y < bottom && ui::contains(right, ctx_.input.mouse_x, ctx_.input.mouse_y);
    if (!pinout::routes(target_).empty()) {
        ui::draw_text(ctx_, fonts_.regular, "Назначить пару TX / RX", x, y, ctx_.palette.text_dim);
        y += 22;
        float bx = x;
        for (const auto& route : pinout::routes(target_)) {
            if (bx + 144 > w - kPad) { bx = x; y += 32; }
            const auto label = route.name + " " + route.tx + "/" + route.rx;
            const ui::Rect r{bx,y,144,28};
            ui::fill_rect(ctx_, r, ctx_.palette.button_bg);
            ui::stroke_rect(ctx_, r, ctx_.palette.panel_border);
            ui::draw_text(ctx_,fonts_.regular,label,bx+5,y+5,ctx_.palette.text);
            if (clicked && ui::contains(r,ctx_.input.mouse_x,ctx_.input.mouse_y)) {
                std::string error;
                if (pinout::assign_route(target_,pinout_,route.name,error)) {
                    for (std::size_t i=0; i<pinout_.pins.size(); ++i)
                        if (pinout_.pins[i].pin == route.tx) selected_ = int(i);
                    editing_label_ = false;
                    rebuild_status();
                    status_ = label + (route.name == "UART1" ? " · проверьте использование UART1 в retarget" :
                        route.name.rfind("CAN",0)==0 ? " · только выводы CAN" : " · скорость настраивается на TX");
                } else status_ = error;
            }
            bx += 150;
        }
        y += 42;
    }
    auto* a = selected_assignment();
    const target::Pin* def = selected_def();
    if (!a) {
        SDL_SetRenderClipRect(renderer_, nullptr);
        ui::draw_text(ctx_, fonts_.regular, "Выберите пин слева (клик).", x, y, ctx_.palette.text_dim);
        return;
    }
    const auto fn = lower(a->function);
    const bool routed = pinout::profile(target_) == pinout::Profile::VK035 &&
        (fn.rfind("uart",0)==0 || fn.rfind("can",0)==0);
    ui::draw_text(ctx_, fonts_.bold, a->pin, x, y, ctx_.palette.text);
    y += 26.0f;
    if (def) {
        std::string meta;
        if (pinout::input_only(*def)) meta += "Только вход  ";
        if (def->adc_channel >= 0) meta += "ADC" + std::to_string(def->adc_channel) + "  ";
        for (const auto& func : def->functions) {
            if (func.rfind("JTAG_", 0) == 0 || func == "SWDIO" || func == "SWCLK") {
                meta += "Отладка " + func + "  ";
                break;
            }
        }
        if (!def->notes.empty()) meta += def->notes;
        if (pinout::profile(target_) == pinout::Profile::VK035 && !a->function.empty() &&
            !routed && fn.rfind("gpio", 0) != 0) meta += "Генерация доступна для GPIO, UART и выводов CAN";
        if (!meta.empty()) { ui::draw_text(ctx_, fonts_.regular, meta, x, y, ctx_.palette.text_dim); y += 22.0f; }
    }

    // Visual pin map (clickable) - compact; skip for very large pinouts.
    if (pinout_.pins.size() <= 96) {
        ui::draw_text(ctx_, fonts_.regular, "Карта пинов (клик):", x, y, ctx_.palette.text_dim);
        y += 20.0f;
        float bx = x, by = y;
        const float bw = 56.0f, bh = 22.0f, gap = 4.0f;
        const float max_x = right.x + right.w - kPad - bw;
        std::string cur_port;
        for (std::size_t i = 0; i < pinout_.pins.size(); ++i) {
            const auto& p = pinout_.pins[i];
            std::string port;
            if (p.pin.size() >= 2 && (p.pin[0]=='P' || p.pin[0]=='p')) port = std::string(1, p.pin[1]);
            if (!port.empty() && port != cur_port) {
                if (!cur_port.empty()) { bx = x; by += bh + gap; }
                cur_port = port;
            }
            if (bx > max_x) { bx = x; by += bh + gap; }
            const bool sel = static_cast<int>(i) == selected_;
            const bool assigned = !p.function.empty() || !p.mode.empty();
            ui::Rect r{bx, by, bw, bh};
            ui::fill_rect(ctx_, r, sel ? ctx_.palette.accent : (assigned ? ctx_.palette.button_active : ctx_.palette.button_bg));
            ui::stroke_rect(ctx_, r, sel ? ctx_.palette.accent : ctx_.palette.panel_border);
            std::string label = p.pin;
            if (label.size() > 6) label = label.substr(0, 6);
            ui::draw_text(ctx_, fonts_.mono, label, r.x + 3.0f, r.y + 4.0f, sel ? ctx_.palette.window_bg : ctx_.palette.text);
            if (clicked && ui::contains(r, ctx_.input.mouse_x, ctx_.input.mouse_y)) {
                selected_ = static_cast<int>(i);
                editing_label_ = false;
            }
            bx += bw + gap;
        }
        y = by + bh + 10.0f;
    } else {
        ui::draw_text(ctx_, fonts_.regular, "Пинов много: выбирайте слева по списку (клик).", x, y, ctx_.palette.text_dim);
        y += 24.0f;
    }

    // Function buttons
    ui::draw_text(ctx_, fonts_.regular, "Функция (клик):", x, y, ctx_.palette.text_dim);
    y += 20.0f;
    if (def && !def->functions.empty()) {
        float bx = x; float by = y;
        const float bw = 132.0f, bh = 26.0f, gap = 6.0f;
        const float max_x = right.x + right.w - kPad - bw;
        for (const std::string& fn : def->functions) {
            if (bx > max_x) { bx = x; by += bh + gap; }
            const bool active = lower(a->function) == lower(fn);
            ui::Rect r{bx, by, bw, bh};
            ui::fill_rect(ctx_, r, active ? ctx_.palette.accent : ctx_.palette.button_bg);
            ui::stroke_rect(ctx_, r, active ? ctx_.palette.accent : ctx_.palette.panel_border);
            std::string label = fn;
            if (label.size() > 16) label = label.substr(0, 15) + "~";
            ui::draw_text(ctx_, fonts_.mono, label, r.x + 6.0f, r.y + 5.0f, active ? ctx_.palette.window_bg : ctx_.palette.text);
            if (clicked && ui::contains(r, ctx_.input.mouse_x, ctx_.input.mouse_y)) {
                a->function = lower(a->function) == lower(fn) ? "" : fn;
                a->mode.clear();
                a->baud.clear();
                rebuild_status();
            }
            bx += bw + gap;
        }
        y = by + bh + 10.0f;
    } else {
        ui::draw_text(ctx_, fonts_.regular, "(нет списка функций в target JSON)", x, y, ctx_.palette.text_dim);
        y += 24.0f;
    }

    if (!routed) {
        // Mode buttons
        ui::draw_text(ctx_, fonts_.regular, "Режим:", x, y, ctx_.palette.text_dim);
        y += 20.0f;
        {
            const char* modes[] = {"", "input", "output", "analog", "af"};
            const char* labels[] = {"(нет)", "input", "output", "analog", "af"};
            float bx = x;
            for (int i = 0; i < 5; ++i) {
                ui::Rect r{bx, y, 84.0f, 26.0f};
                if (i == 2 && def && pinout::input_only(*def)) continue;
                if (i > 2 && pinout::profile(target_) == pinout::Profile::VK035) continue;
                const bool active = lower(a->mode) == modes[i];
                ui::fill_rect(ctx_, r, active ? ctx_.palette.accent : ctx_.palette.button_bg);
                ui::stroke_rect(ctx_, r, active ? ctx_.palette.accent : ctx_.palette.panel_border);
                ui::draw_text(ctx_, fonts_.regular, labels[i], r.x + 8.0f, r.y + 5.0f, active ? ctx_.palette.window_bg : ctx_.palette.text);
                if (clicked && ui::contains(r, ctx_.input.mouse_x, ctx_.input.mouse_y)) {
                    a->mode = modes[i];
                    if (lower(a->function).rfind("gpio_", 0) == 0) a->function.clear();
                    rebuild_status();
                }
                bx += 90.0f;
            }
            y += 34.0f;
        }

    }
    auto choices = [&](const char* title, std::string& value,
                       std::initializer_list<std::pair<const char*, const char*>> options) {
        ui::draw_text(ctx_, fonts_.regular, title, x, y, ctx_.palette.text_dim);
        y += 20;
        float bx = x;
        for (auto option : options) {
            if (bx + 106 > right.x + right.w - kPad) { bx = x; y += 31; }
            const ui::Rect r{bx, y, 106, 26};
            const bool active = value == option.first ||
                (value == "pp" && option.first[0] == 0) || (value == "med" && std::string(option.first) == "medium");
            ui::fill_rect(ctx_, r, active ? ctx_.palette.accent : ctx_.palette.button_bg);
            ui::draw_text(ctx_, fonts_.regular, option.second, bx + 6, y + 5,
                          active ? ctx_.palette.window_bg : ctx_.palette.text);
            if (clicked && ui::contains(r, ctx_.input.mouse_x, ctx_.input.mouse_y)) {
                value = option.first;
                rebuild_status();
            }
            bx += 112;
        }
        y += 34;
    };
    const auto model = pinout::profile(target_);
    if (routed && (fn == "uart0_tx" || fn == "uart1_tx")) {
        choices("UART · 8N1 · бод", a->baud, {{"", "Только пины"}, {"9600", "9600"}, {"38400", "38400"},
                {"57600", "57600"}, {"115200", "115200"}});
    } else if (pinout::output_mode(*a) && !routed) {
        if (model == pinout::Profile::VK035) {
            choices("Тип выхода", a->drive, {{"", "Push-pull"}, {"od", "Open drain"}, {"os", "Open source"}});
            choices("Начальный уровень", a->initial, {{"", "Сохранить"}, {"low", "0"}, {"high", "1"}});
        } else if (model == pinout::Profile::STM32F1) {
            choices("Скорость выхода", a->speed, {{"", "Авто"}, {"low", "2 МГц"}, {"medium", "10 МГц"}, {"high", "50 МГц"}});
        } else if (model == pinout::Profile::STM32F4) {
            choices("Скорость выхода", a->speed, {{"", "Авто"}, {"low", "Низкая"}, {"medium", "Средняя"},
                    {"high", "Высокая"}, {"very_high", "Максимум"}});
        }
    }

    // Pull buttons
    if (routed) {
        ui::draw_text(ctx_, fonts_.regular, "Для снятия назначения выберите вывод и нажмите Delete", x, y, ctx_.palette.text_dim);
        y += 26;
    } else if (def && pinout::input_only(*def) && def->index >= 34 &&
        (target_.name == "esp32" || target_.idf_target == "esp32")) {
        ui::draw_text(ctx_, fonts_.regular, "Только внешняя подтяжка", x, y, ctx_.palette.text_dim);
        if (!a->pull.empty() && y >= top && y + 24 <= bottom && ui::button(ctx_, "clear_pull", {x + 236, y, 108, 24}, "Сбросить")) {
            a->pull.clear();
            rebuild_status();
        }
        y += 26;
    } else {
        ui::draw_text(ctx_, fonts_.regular, "Подтяжка:", x, y, ctx_.palette.text_dim);
        y += 20.0f;
        {
            const char* pulls[] = {"", "none", "up", "down"};
            const char* labels[] = {"(нет)", "none", "up", "down"};
            float bx = x;
            for (int i = 0; i < 4; ++i) {
                ui::Rect r{bx, y, 84.0f, 26.0f};
                const bool active = lower(a->pull) == pulls[i];
                ui::fill_rect(ctx_, r, active ? ctx_.palette.accent : ctx_.palette.button_bg);
                ui::stroke_rect(ctx_, r, active ? ctx_.palette.accent : ctx_.palette.panel_border);
                ui::draw_text(ctx_, fonts_.regular, labels[i], r.x + 8.0f, r.y + 5.0f, active ? ctx_.palette.window_bg : ctx_.palette.text);
                if (clicked && ui::contains(r, ctx_.input.mouse_x, ctx_.input.mouse_y)) { a->pull = pulls[i]; rebuild_status(); }
                bx += 90.0f;
            }
            y += 34.0f;
        }

    }
    ui::draw_text(ctx_, fonts_.regular, "Метка (клик, ввод, Enter):", x, y, ctx_.palette.text_dim);
    y += 20.0f;
    {
        ui::Rect lr{x, y - 2.0f, 320.0f, 24.0f};
        ui::fill_rect(ctx_, lr, ctx_.palette.panel_bg);
        ui::stroke_rect(ctx_, lr, editing_label_ ? ctx_.palette.accent : ctx_.palette.panel_border);
        ui::draw_text(ctx_, fonts_.mono, a->label.empty() ? std::string("(пусто)") : (a->label + (editing_label_ ? "_" : "")), lr.x + 6.0f, lr.y + 4.0f, ctx_.palette.text);
        if (clicked && ui::contains(lr, ctx_.input.mouse_x, ctx_.input.mouse_y)) editing_label_ = true;
    }
    y += 28.0f;
    ui::draw_text(ctx_, fonts_.regular, "Del — сбросить пин    Ctrl+S — сохранить    Ctrl+G — код", x, y, ctx_.palette.text_dim);
    detail_limit_ = std::max(0.0f, y + detail_scroll_ + 34 - bottom);
    detail_scroll_ = std::min(detail_scroll_, detail_limit_);
    if (detail_limit_ > 0) {
        const float track = bottom - top;
        const float thumb = track * track / (track + detail_limit_);
        ui::fill_rect(ctx_, {w - 6, top + (track - thumb) * detail_scroll_ / detail_limit_, 4, thumb}, ctx_.palette.accent);
    }
    SDL_SetRenderClipRect(renderer_, nullptr);
}

void PinoutWindow::draw_status() {
    const float w = static_cast<float>(width_);
    const float h = static_cast<float>(height_);
    ui::fill_rect(ctx_, ui::Rect{0, h - kStatusH, w, kStatusH}, ctx_.palette.panel_bg);
    std::string text = status_;
    if (!issues_text_.empty()) text += " | " + issues_text_;
    ui::draw_text(ctx_, fonts_.regular, text, kPad, h - kStatusH + 7.0f,
                  issues_text_.empty() ? ctx_.palette.text_dim : ctx_.palette.accent);
}

} // namespace ide
