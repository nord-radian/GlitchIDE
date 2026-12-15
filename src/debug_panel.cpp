#include "debug_panel.hpp"

#include <algorithm>
#include <cmath>

namespace debug {

namespace {

bool hovered(const ui::Context& ctx, ui::Rect r) {
    return ui::contains(r, ctx.input.mouse_x, ctx.input.mouse_y);
}

// A click ends over the rectangle: the buttons of the list rows work this way.
bool released_in(const ui::Context& ctx, ui::Rect r) {
    return ctx.input.released && hovered(ctx, r);
}

SDL_Color error_color(const ui::Context& ctx) {
    return ui::is_light_palette(ctx.palette) ? SDL_Color{180, 0, 0, 255} : SDL_Color{240, 110, 110, 255};
}

std::vector<std::string> wrap_text(TTF_Font* font, const std::string& text, float max_w) {
    std::vector<std::string> lines;
    std::string current;
    std::size_t start = 0;
    while (true) {
        const std::size_t space = text.find(' ', start);
        const std::string word = text.substr(start, space == std::string::npos ? std::string::npos : space - start);
        const std::string candidate = current.empty() ? word : current + " " + word;
        if (!current.empty() && ui::text_width(font, candidate) > max_w) {
            lines.push_back(current);
            current = word;
        } else {
            current = candidate;
        }
        if (space == std::string::npos) break;
        start = space + 1;
    }
    lines.push_back(current);
    return lines;
}

Panel::Request request(Panel::Request::Kind kind, int index = 0) {
    Panel::Request q;
    q.kind = kind;
    q.index = index;
    return q;
}

} // namespace

void Panel::draw(ui::Context& ctx, const ui::Fonts& fonts, ui::Rect r, const Snapshot& snap,
                 const std::vector<Spot>& spots) {
    const ui::Palette& pal = ctx.palette;
    ui::fill_rect(ctx, r, pal.panel_bg);
    ui::fill_rect(ctx, ui::Rect{r.x, r.y, 1.0f, r.h}, pal.panel_border);

    const float x = r.x + 12.0f;
    const float w = r.w - 24.0f;
    const float line_h = ui::text_height(fonts.regular) + 2.0f;
    float y = r.y + 10.0f;
    ui::draw_text(ctx, fonts.bold, "Отладка", x, y, pal.text);
    y += ui::text_height(fonts.bold) + 4.0f;

    SDL_Color state_color = pal.text_dim;
    if (snap.state == State::Halted) state_color = pal.accent;
    else if (snap.state == State::Running) state_color = pal.text;
    else if (snap.state == State::Error) state_color = error_color(ctx);
    for (const std::string& line : wrap_text(fonts.regular, state_title(snap.state, snap.reason), w)) {
        ui::draw_text(ctx, fonts.regular, line, x, y, state_color);
        y += line_h;
    }
    if (snap.state == State::Error && !snap.error.empty()) {
        for (const std::string& line : wrap_text(fonts.regular, snap.error, w)) {
            ui::draw_text(ctx, fonts.regular, line, x, y, error_color(ctx));
            y += line_h;
        }
    }

    y += 6.0f;
    struct Command {
        const char* label;
        const char* id;
        Key key;
        bool shift;
    };
    static const Command commands[] = {
        {"Пуск", "dbg:cmd:0", Key::F5, false},
        {"Стоп", "dbg:cmd:1", Key::F5, true},
        {"Шаг", "dbg:cmd:2", Key::F10, false},
        {"Внутрь", "dbg:cmd:3", Key::F11, false},
        {"Наружу", "dbg:cmd:4", Key::F11, true},
    };
    const float gap = 4.0f;
    const float bw = (w - gap * 4.0f) / 5.0f;
    for (int i = 0; i < 5; ++i) {
        const Action action = key_action(commands[i].key, commands[i].shift, snap.state);
        const ui::Rect br{x + static_cast<float>(i) * (bw + gap), y, bw, 26.0f};
        if (ui::button(ctx, commands[i].id, br, commands[i].label, action != Action::None)) {
            Request q = request(Request::Kind::Run);
            q.action = action;
            requests_.push_back(q);
        }
    }

    y += 26.0f + 8.0f;
    static const char* const tab_names[] = {"Стек", "Переменные", "Точки", "Консоль"};
    static const char* const tab_ids[] = {"dbg:tab:0", "dbg:tab:1", "dbg:tab:2", "dbg:tab:3"};
    float widths[4];
    float total = 0.0f;
    for (int i = 0; i < 4; ++i) {
        widths[i] = ui::text_width(fonts.regular, tab_names[i]) + 16.0f;
        total += widths[i];
    }
    float tx = x;
    for (int i = 0; i < 4; ++i) {
        const float tw = widths[i] * w / total;
        const ui::Rect tr{tx, y, tw, 28.0f};
        if (ui::tab_button(ctx, tab_ids[i], tr, tab_names[i], tab_ == static_cast<Tab>(i), true)) {
            tab_ = static_cast<Tab>(i);
        }
        tx += tw;
    }
    y += 28.0f;
    ui::fill_rect(ctx, ui::Rect{x, y, w, 1.0f}, pal.panel_border);
    y += 7.0f;

    const float bottom = r.y + r.h - 8.0f;
    const float input_h = 26.0f;
    const bool console_tab = tab_ == Tab::Console;
    const ui::Rect list{x, y, w, (console_tab ? bottom - input_h - 8.0f : bottom) - y};
    switch (tab_) {
        case Tab::Stack:
            draw_stack(ctx, fonts, list, snap);
            break;
        case Tab::Locals:
            draw_locals(ctx, fonts, list, snap);
            break;
        case Tab::Breakpoints:
            draw_breakpoints(ctx, fonts, list, snap, spots);
            break;
        case Tab::Console:
            draw_console(ctx, fonts, list, snap);
            draw_input(ctx, fonts, ui::Rect{x, bottom - input_h, w, input_h});
            break;
    }
}

void Panel::message(ui::Context& ctx, const ui::Fonts& fonts, ui::Rect list, const std::string& text) {
    float y = list.y + 4.0f;
    const float line_h = ui::text_height(fonts.regular) + 2.0f;
    for (const std::string& line : wrap_text(fonts.regular, text, list.w)) {
        ui::draw_text(ctx, fonts.regular, line, list.x, y, ctx.palette.text_dim);
        y += line_h;
    }
}

int Panel::clamp_scroll(int tab, int count, int visible) {
    const int last_first = std::max(0, count - visible);
    const int value = std::clamp(static_cast<int>(scroll_[tab]), 0, last_first);
    scroll_[tab] = static_cast<float>(value);
    return value;
}

void Panel::draw_stack(ui::Context& ctx, const ui::Fonts& fonts, ui::Rect list, const Snapshot& snap) {
    if (snap.frames.empty()) {
        message(ctx, fonts, list, snap.state == State::Halted ? "Стек пуст" : "Стек появится при остановке программы");
        return;
    }
    const float row_h = 20.0f;
    const int count = static_cast<int>(snap.frames.size());
    const int visible = std::max(1, static_cast<int>(list.h / row_h));
    const int first = clamp_scroll(0, count, visible);
    const bool clickable = snap.state == State::Halted;
    const float text_y = (row_h - ui::text_height(fonts.regular)) / 2.0f;

    const SDL_Rect clip{static_cast<int>(list.x), static_cast<int>(list.y), static_cast<int>(list.w), static_cast<int>(list.h)};
    SDL_SetRenderClipRect(ctx.renderer, &clip);
    for (int i = first; i < std::min(count, first + visible); ++i) {
        const Frame& f = snap.frames[static_cast<std::size_t>(i)];
        const ui::Rect row{list.x, list.y + static_cast<float>(i - first) * row_h, list.w, row_h};
        const bool selected = f.level == frame_level_;
        if (clickable && hovered(ctx, row)) ui::fill_rect(ctx, row, ctx.palette.button_hover);
        if (selected) ui::fill_rect(ctx, ui::Rect{row.x, row.y + 3.0f, 3.0f, row_h - 6.0f}, ctx.palette.accent);
        ui::draw_text(ctx, fonts.regular, frame_text(f), row.x + 10.0f, row.y + text_y,
                      selected ? ctx.palette.accent : ctx.palette.text);
        if (clickable && released_in(ctx, row)) {
            frame_level_ = f.level;
            requests_.push_back(request(Request::Kind::SelectFrame, f.level));
        }
    }
    SDL_SetRenderClipRect(ctx.renderer, nullptr);
}

void Panel::draw_locals(ui::Context& ctx, const ui::Fonts& fonts, ui::Rect list, const Snapshot& snap) {
    if (snap.locals.empty()) {
        message(ctx, fonts, list, snap.state == State::Halted ? "Локальных переменных нет"
                                                              : "Переменные доступны при остановке программы");
        return;
    }
    const float row_h = 20.0f;
    const int count = static_cast<int>(snap.locals.size());
    const int visible = std::max(1, static_cast<int>(list.h / row_h));
    const int first = clamp_scroll(1, count, visible);
    const float text_y = (row_h - ui::text_height(fonts.regular)) / 2.0f;

    const SDL_Rect clip{static_cast<int>(list.x), static_cast<int>(list.y), static_cast<int>(list.w), static_cast<int>(list.h)};
    SDL_SetRenderClipRect(ctx.renderer, &clip);
    for (int i = first; i < std::min(count, first + visible); ++i) {
        const float y = list.y + static_cast<float>(i - first) * row_h;
        ui::draw_text(ctx, fonts.regular, variable_text(snap.locals[static_cast<std::size_t>(i)]), list.x + 4.0f,
                      y + text_y, ctx.palette.text);
    }
    SDL_SetRenderClipRect(ctx.renderer, nullptr);
}

void Panel::draw_breakpoints(ui::Context& ctx, const ui::Fonts& fonts, ui::Rect list, const Snapshot& snap,
                             const std::vector<Spot>& spots) {
    if (spots.empty()) {
        message(ctx, fonts, list, "Точек останова нет. Поставьте курсор на строку и нажмите F9.");
        return;
    }
    const ui::Palette& pal = ctx.palette;
    const float row_h = 22.0f;
    const int count = static_cast<int>(spots.size());
    const int visible = std::max(1, static_cast<int>(list.h / row_h));
    const int first = clamp_scroll(2, count, visible);
    const bool connected = snap.state == State::Halted || snap.state == State::Running;
    const float text_y = (row_h - ui::text_height(fonts.regular)) / 2.0f;

    const SDL_Rect clip{static_cast<int>(list.x), static_cast<int>(list.y), static_cast<int>(list.w), static_cast<int>(list.h)};
    SDL_SetRenderClipRect(ctx.renderer, &clip);
    for (int i = first; i < std::min(count, first + visible); ++i) {
        const Spot& s = spots[static_cast<std::size_t>(i)];
        const Breakpoint* installed = breakpoint_for(snap.breakpoints, s);
        const ui::Rect row{list.x, list.y + static_cast<float>(i - first) * row_h, list.w, row_h};
        if (hovered(ctx, row)) ui::fill_rect(ctx, row, pal.button_hover);

        const ui::Rect box{row.x + 2.0f, row.y + (row_h - 14.0f) / 2.0f, 14.0f, 14.0f};
        ui::stroke_rect(ctx, box, s.enabled ? pal.accent : pal.panel_border);
        if (s.enabled) ui::fill_rect(ctx, ui::Rect{box.x + 3.0f, box.y + 3.0f, 8.0f, 8.0f}, pal.accent);

        const ui::Rect del{row.x + row.w - 22.0f, row.y + 2.0f, 18.0f, row_h - 4.0f};
        ui::stroke_rect(ctx, del, pal.panel_border);
        const float cross_w = ui::text_width(fonts.regular, "x");
        ui::draw_text(ctx, fonts.regular, "x", del.x + (del.w - cross_w) / 2.0f, row.y + text_y, pal.text_dim);

        const std::string label = spot_text(s);
        const float label_x = row.x + 26.0f;
        ui::draw_text(ctx, fonts.regular, label, label_x, row.y + text_y, s.enabled ? pal.text : pal.text_dim);
        const std::string status = spot_status(s, connected, installed != nullptr);
        if (!status.empty()) {
            const float status_x = label_x + ui::text_width(fonts.regular, label) + 10.0f;
            ui::draw_text(ctx, fonts.regular, status, status_x, row.y + text_y, pal.text_dim);
        }

        if (released_in(ctx, del)) {
            requests_.push_back(request(Request::Kind::DeleteSpot, i));
        } else if (released_in(ctx, box)) {
            requests_.push_back(request(Request::Kind::ToggleSpot, i));
        } else if (released_in(ctx, row)) {
            requests_.push_back(request(Request::Kind::OpenSpot, i));
        }
    }
    SDL_SetRenderClipRect(ctx.renderer, nullptr);
}

void Panel::draw_console(ui::Context& ctx, const ui::Fonts& fonts, ui::Rect list, const Snapshot& snap) {
    if (snap.console.empty()) {
        message(ctx, fonts, list, "Здесь вывод gdb и сообщения об ошибках. Команду введите ниже, например: info breakpoints");
        return;
    }
    const float line_h = ui::text_height(fonts.mono);
    const int count = static_cast<int>(snap.console.size());
    const int visible = std::max(1, static_cast<int>(list.h / line_h));
    const int from_bottom = clamp_scroll(3, count, visible);
    const int end = count - from_bottom;
    const int start = std::max(0, end - visible);

    const SDL_Rect clip{static_cast<int>(list.x), static_cast<int>(list.y), static_cast<int>(list.w), static_cast<int>(list.h)};
    SDL_SetRenderClipRect(ctx.renderer, &clip);
    for (int i = start; i < end; ++i) {
        const std::string& line = snap.console[static_cast<std::size_t>(i)];
        const SDL_Color color = is_error_line(line) ? error_color(ctx) : ctx.palette.text;
        ui::draw_text(ctx, fonts.mono, line, list.x + 2.0f, list.y + static_cast<float>(i - start) * line_h, color);
    }
    SDL_SetRenderClipRect(ctx.renderer, nullptr);
}

void Panel::draw_input(ui::Context& ctx, const ui::Fonts& fonts, ui::Rect r) {
    const ui::Palette& pal = ctx.palette;
    ui::fill_rect(ctx, r, pal.window_bg);
    ui::stroke_rect(ctx, r, console_focus_ ? pal.accent : pal.panel_border);
    const float text_y = (r.h - ui::text_height(fonts.mono)) / 2.0f;
    if (input_.text().empty() && !console_focus_) {
        ui::draw_text(ctx, fonts.mono, "> команда gdb", r.x + 6.0f, r.y + text_y, pal.text_dim);
    } else {
        ui::draw_text(ctx, fonts.mono, "> " + input_.text() + (console_focus_ ? "_" : ""), r.x + 6.0f, r.y + text_y, pal.text);
    }
    if (released_in(ctx, r)) console_focus_ = true;
}

bool Panel::key(SDL_Keycode k, SDL_Keymod mod) {
    if (!console_focus_) return false;
    if (k == SDLK_ESCAPE) {
        console_focus_ = false;
        return true;
    }
    if (k == SDLK_RETURN || k == SDLK_KP_ENTER) {
        const std::string command = input_.text();
        if (!command.empty()) {
            Request q = request(Request::Kind::Command);
            q.text = command;
            requests_.push_back(q);
            input_.set("");
            scroll_[3] = 0.0f;
        }
        return true;
    }
    input_.key(k, mod);
    return true;
}

void Panel::text(const char* utf8) {
    if (console_focus_) input_.insert(utf8);
}

void Panel::wheel(float lines) {
    const int i = static_cast<int>(tab_);
    scroll_[i] += tab_ == Tab::Console ? lines * 3.0f : -lines * 3.0f;
    if (scroll_[i] < 0.0f) scroll_[i] = 0.0f;
}

std::vector<Panel::Request> Panel::take_requests() {
    std::vector<Request> out;
    out.swap(requests_);
    return out;
}

} // namespace debug
