#include "analysis_window.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace ide {

namespace {

constexpr float kHeaderH = 52.0f;
constexpr float kStatusH = 26.0f;
constexpr float kFuncW = 340.0f;
constexpr float kPad = 16.0f;

std::string size_text(std::uint64_t bytes) {
    if (bytes < 1024) return std::to_string(bytes) + " Б";
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.1f КБ", static_cast<double>(bytes) / 1024.0);
    return buf;
}

std::string hex_addr(std::uint64_t addr) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "0x%08llX", static_cast<unsigned long long>(addr));
    return buf;
}

SDL_Color kind_color(analysis::Kind kind) {
    switch (kind) {
        case analysis::Kind::Code: return SDL_Color{70, 130, 230, 255};
        case analysis::Kind::ReadOnly: return SDL_Color{80, 170, 110, 255};
        case analysis::Kind::Data: return SDL_Color{230, 150, 60, 255};
        case analysis::Kind::Bss: return SDL_Color{170, 110, 220, 255};
        case analysis::Kind::Other: break;
    }
    return SDL_Color{150, 150, 150, 255};
}

const char* kind_name(analysis::Kind kind) {
    switch (kind) {
        case analysis::Kind::Code: return "код";
        case analysis::Kind::ReadOnly: return "константы";
        case analysis::Kind::Data: return "данные";
        case analysis::Kind::Bss: return "BSS";
        case analysis::Kind::Other: break;
    }
    return "прочее";
}

} // namespace

bool AnalysisWindow::open(const ui::Palette& palette, const ui::Fonts& fonts) {
    if (window_) return true;
    window_ = SDL_CreateWindow("Glitch IDE - анализ прошивки", width_, height_,
                               SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window_) return false;
    SDL_SetWindowMinimumSize(window_, 640, 420);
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

void AnalysisWindow::close() {
    if (renderer_) SDL_DestroyRenderer(renderer_);
    if (window_) SDL_DestroyWindow(window_);
    renderer_ = nullptr;
    window_ = nullptr;
}

void AnalysisWindow::set_report(const std::string& target, analysis::Report report) {
    target_ = target;
    report_ = std::move(report);
    has_report_ = true;
    mem_scroll_ = 0.0f;
}

void AnalysisWindow::set_disassembly(analysis::Disassembly disasm) {
    disasm_ = std::move(disasm);
    has_disasm_ = true;
    disasm_loading_ = false;
    top_line_ = 0;
    func_scroll_ = 0.0f;
}

void AnalysisWindow::clear_disassembly() {
    disasm_ = analysis::Disassembly{};
    has_disasm_ = false;
    disasm_loading_ = false;
    top_line_ = 0;
    func_scroll_ = 0.0f;
}

void AnalysisWindow::handle_event(const SDL_Event& raw) {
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
        case SDL_EVENT_TEXT_INPUT:
            if (tab_ == kTabDisasm) {
                filter_ += e.text.text;
                func_scroll_ = 0.0f;
            }
            break;
        case SDL_EVENT_KEY_DOWN: {
            const SDL_Keycode key = e.key.key;
            const bool ctrl = (e.key.mod & SDL_KMOD_CTRL) != 0;
            if (ctrl && key == SDLK_1) tab_ = kTabMemory;
            else if (ctrl && key == SDLK_2) tab_ = kTabDisasm;
            else if (tab_ == kTabDisasm) {
                const int page = std::max(1, static_cast<int>(height_ / 20));
                if (key == SDLK_UP) top_line_ -= 1;
                else if (key == SDLK_DOWN) top_line_ += 1;
                else if (key == SDLK_PAGEUP) top_line_ -= page;
                else if (key == SDLK_PAGEDOWN) top_line_ += page;
                else if (key == SDLK_HOME) top_line_ = 0;
                else if (key == SDLK_END) top_line_ = static_cast<int>(disasm_.lines.size());
                else if (key == SDLK_BACKSPACE && !filter_.empty()) {
                    std::size_t cut = filter_.size() - 1;
                    while (cut > 0 && (static_cast<unsigned char>(filter_[cut]) & 0xC0) == 0x80) --cut;
                    filter_.erase(cut);
                    func_scroll_ = 0.0f;
                }
            }
            break;
        }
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
            if (tab_ == kTabDisasm) {
                for (const auto& [row, index] : func_hits_) {
                    if (ui::contains(row, e.button.x, e.button.y)) {
                        top_line_ = static_cast<int>(disasm_.functions[index].second);
                        break;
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
        case SDL_EVENT_MOUSE_WHEEL: {
            const float mx = ctx_.input.mouse_x;
            const float my = ctx_.input.mouse_y;
            if (tab_ == kTabMemory) {
                mem_scroll_ -= e.wheel.y * 40.0f;
            } else if (ui::contains(ui::Rect{0, kHeaderH, kFuncW, static_cast<float>(height_)}, mx, my)) {
                func_scroll_ -= e.wheel.y * 20.0f;
            } else {
                top_line_ -= static_cast<int>(std::lround(e.wheel.y * 3.0f));
            }
            break;
        }
        default:
            break;
    }
}

void AnalysisWindow::set_clip(const ui::Rect& r) {
    SDL_Rect c{static_cast<int>(r.x), static_cast<int>(r.y), static_cast<int>(r.w), static_cast<int>(r.h)};
    SDL_SetRenderClipRect(renderer_, &c);
}

void AnalysisWindow::clear_clip() {
    SDL_SetRenderClipRect(renderer_, nullptr);
}

void AnalysisWindow::draw_header() {
    const float w = static_cast<float>(width_);
    ui::fill_rect(ctx_, ui::Rect{0, 0, w, kHeaderH}, ctx_.palette.panel_bg);
    const char* labels[2] = {"Карта памяти", "Дизассемблер"};
    for (int i = 0; i < 2; ++i) {
        tabs_[i] = ui::Rect{kPad + i * 170.0f, 11.0f, 156.0f, 30.0f};
        if (ui::tab_button(ctx_, i == 0 ? "tab_mem" : "tab_disasm", tabs_[i], labels[i], tab_ == i, true)) {
            tab_ = i;
        }
    }
}

void AnalysisWindow::draw_status() {
    const float w = static_cast<float>(width_);
    const float y = static_cast<float>(height_) - kStatusH;
    ui::fill_rect(ctx_, ui::Rect{0, y, w, kStatusH}, ctx_.palette.panel_bg);
    std::string text = target_.empty() ? std::string("нет сборки") : target_;
    if (has_report_ && report_.linked) {
        for (const analysis::Region& r : report_.regions) {
            text += "   " + r.name + " " + size_text(r.used) + " / " + size_text(r.length);
        }
    }
    ui::draw_text(ctx_, fonts_.regular, text, kPad, y + 5.0f, ctx_.palette.text_dim);
    if (has_report_ && !report_.error.empty()) {
        const bool light = ui::is_light_palette(ctx_.palette);
        const SDL_Color red = light ? SDL_Color{180, 0, 0, 255} : SDL_Color{240, 110, 110, 255};
        const std::string warn = "не помещается: " + report_.error;
        ui::draw_text(ctx_, fonts_.regular, warn, w - kPad - ui::text_width(fonts_.regular, warn), y + 5.0f, red);
    }
}

void AnalysisWindow::draw_memory(const ui::Rect& area) {
    const float x = area.x + kPad;
    const float w = area.w - 2 * kPad;
    const float top = area.y + 10.0f - mem_scroll_;
    float y = top;
    set_clip(area);
    const bool light = ui::is_light_palette(ctx_.palette);
    const SDL_Color red = light ? SDL_Color{180, 0, 0, 255} : SDL_Color{240, 110, 110, 255};

    auto heading = [&](const char* text) {
        ui::draw_text(ctx_, fonts_.bold, text, x, y, ctx_.palette.text);
        y += 26.0f;
    };
    auto row_text = [&](float col, const std::string& text, SDL_Color color) {
        ui::draw_text(ctx_, fonts_.mono, text, x + col, y, color);
    };

    if (!has_report_) {
        ui::draw_text(ctx_, fonts_.regular, "Соберите проект (Ctrl+B), чтобы увидеть карту памяти.",
                      x, y, ctx_.palette.text_dim);
    } else {
        if (!report_.linked) {
            std::string text = "Прошивка не собрана";
            if (!report_.error.empty()) text += ": " + report_.error;
            ui::draw_text(ctx_, fonts_.bold, text, x, y, red);
        } else if (report_.bin_size > 0) {
            ui::draw_text(ctx_, fonts_.bold,
                          "Образ BIN для программатора: " + size_text(report_.bin_size) + " (" + std::to_string(report_.bin_size) + " байт)",
                          x, y, ctx_.palette.text);
        }
        y += 28.0f;

        heading("Регионы памяти");
        auto usage_bar = [&](const ui::Rect& bar, const analysis::Region& r) {
            const float total = static_cast<float>(std::max(r.used, r.length));
            const float px = total > 0.0f ? bar.w / total : 0.0f;
            const float used_end = bar.x + static_cast<float>(r.used) * px;
            const float limit_x = bar.x + static_cast<float>(r.length) * px;
            const bool flash = r.name.find("FLASH") != std::string::npos;
            ui::fill_rect(ctx_, bar, ctx_.palette.button_bg);
            if (r.used > 0) {
                ui::fill_rect(ctx_, ui::Rect{bar.x, bar.y, used_end - bar.x, bar.h},
                              kind_color(flash ? analysis::Kind::Code : analysis::Kind::Data));
            }
            if (r.bounded && r.length > 0) {
                std::vector<const analysis::Section*> parts;
                for (const analysis::Section& sec : report_.sections) {
                    const bool in_region = sec.addr >= r.origin && sec.addr < r.origin + r.length;
                    const bool wanted = flash ? (sec.kind == analysis::Kind::Code || sec.kind == analysis::Kind::ReadOnly)
                                              : (sec.kind == analysis::Kind::Data || sec.kind == analysis::Kind::Bss);
                    if (in_region && wanted) parts.push_back(&sec);
                }
                std::sort(parts.begin(), parts.end(), [](const analysis::Section* a, const analysis::Section* b) {
                    return a->addr < b->addr;
                });
                float cx = bar.x;
                for (const analysis::Section* sec : parts) {
                    const float sw = std::min(static_cast<float>(sec->size) * px, used_end - cx);
                    if (sw <= 0.0f) break;
                    ui::fill_rect(ctx_, ui::Rect{cx, bar.y, sw, bar.h}, kind_color(sec->kind));
                    cx += sw;
                }
            }
            if (r.overflow > 0) {
                ui::fill_rect(ctx_, ui::Rect{limit_x, bar.y, used_end - limit_x, bar.h}, SDL_Color{220, 40, 40, 150});
                ui::fill_rect(ctx_, ui::Rect{limit_x - 1.0f, bar.y - 4.0f, 2.0f, bar.h + 8.0f}, ctx_.palette.text);
            }
            ui::stroke_rect(ctx_, bar, r.overflow > 0 ? red : ctx_.palette.panel_border);
        };
        for (const analysis::Region& r : report_.regions) {
            const double pct = r.length ? 100.0 * static_cast<double>(r.used) / static_cast<double>(r.length) : 0.0;
            char pct_buf[16];
            std::snprintf(pct_buf, sizeof pct_buf, "%.1f%%", pct);
            std::string line = r.name + "   занято " + size_text(r.used) + "   доступно " + size_text(r.length)
                + " (" + pct_buf + ")";
            ui::draw_text(ctx_, fonts_.regular, line, x, y, ctx_.palette.text);
            if (r.overflow > 0) {
                const std::string over = "   не хватает: " + size_text(r.overflow) + " (" + std::to_string(r.overflow) + " байт)";
                ui::draw_text(ctx_, fonts_.regular, over, x + ui::text_width(fonts_.regular, line), y, red);
            }
            y += 22.0f;
            usage_bar(ui::Rect{x, y, w, 24.0f}, r);
            y += 24.0f + 18.0f;
        }
        float legend_x = x;
        for (analysis::Kind k : {analysis::Kind::Code, analysis::Kind::ReadOnly, analysis::Kind::Data, analysis::Kind::Bss}) {
            ui::fill_rect(ctx_, ui::Rect{legend_x, y + 4.0f, 12.0f, 12.0f}, kind_color(k));
            ui::draw_text(ctx_, fonts_.regular, kind_name(k), legend_x + 18.0f, y, ctx_.palette.text_dim);
            legend_x += 150.0f;
        }
        y += 34.0f;

        heading("Объекты по файлам (flash, RAM)");
        row_text(0, "файл", ctx_.palette.text_dim);
        row_text(w * 0.62f, "flash", ctx_.palette.text_dim);
        row_text(w * 0.80f, "RAM", ctx_.palette.text_dim);
        y += 20.0f;
        for (std::size_t i = 0; i < report_.objects.size() && i < 60; ++i) {
            const analysis::ObjectUse& o = report_.objects[i];
            row_text(0, o.object, ctx_.palette.text);
            row_text(w * 0.62f, std::to_string(o.flash), ctx_.palette.text);
            row_text(w * 0.80f, std::to_string(o.ram), ctx_.palette.text);
            y += 19.0f;
        }
        y += 14.0f;

        heading("Крупнейшие символы");
        if (!report_.linked) {
            ui::draw_text(ctx_, fonts_.regular, "Символы появятся после успешной сборки.", x, y, ctx_.palette.text_dim);
            y += 24.0f;
        } else {
            row_text(0, "символ", ctx_.palette.text_dim);
            row_text(w * 0.50f, "адрес", ctx_.palette.text_dim);
            row_text(w * 0.70f, "размер", ctx_.palette.text_dim);
            row_text(w * 0.85f, "тип", ctx_.palette.text_dim);
            y += 20.0f;
            for (std::size_t i = 0; i < report_.symbols.size() && i < 80; ++i) {
                const analysis::Symbol& sym = report_.symbols[i];
                row_text(0, sym.name, ctx_.palette.text);
                row_text(w * 0.50f, hex_addr(sym.addr), ctx_.palette.text_dim);
                row_text(w * 0.70f, std::to_string(sym.size), ctx_.palette.text);
                row_text(w * 0.85f, sym.code ? "функция" : "данные", ctx_.palette.text_dim);
                y += 19.0f;
            }
        }
        y += 14.0f;

        heading("Секции (по размеру)");
        row_text(0, "секция", ctx_.palette.text_dim);
        row_text(w * 0.45f, "адрес", ctx_.palette.text_dim);
        row_text(w * 0.65f, "размер", ctx_.palette.text_dim);
        row_text(w * 0.85f, "тип", ctx_.palette.text_dim);
        y += 20.0f;
        for (const analysis::Section& sec : report_.sections) {
            row_text(0, sec.name, ctx_.palette.text);
            row_text(w * 0.45f, hex_addr(sec.addr), ctx_.palette.text_dim);
            row_text(w * 0.65f, std::to_string(sec.size), ctx_.palette.text);
            row_text(w * 0.85f, kind_name(sec.kind), kind_color(sec.kind));
            y += 19.0f;
        }
    }
    mem_height_ = y - top + mem_scroll_;
    mem_scroll_ = std::clamp(mem_scroll_, 0.0f, std::max(0.0f, mem_height_ - area.h));
    clear_clip();
}

void AnalysisWindow::draw_disasm(const ui::Rect& area) {
    const float line_h = static_cast<float>(TTF_GetFontLineSkip(fonts_.mono));
    ui::Rect left{area.x, area.y, kFuncW, area.h};
    ui::Rect right{area.x + kFuncW, area.y, area.w - kFuncW, area.h};
    ui::fill_rect(ctx_, left, ctx_.palette.panel_bg);

    ui::Rect filter{left.x + 8.0f, left.y + 8.0f, left.w - 16.0f, 26.0f};
    ui::fill_rect(ctx_, filter, ctx_.palette.button_bg);
    ui::stroke_rect(ctx_, filter, ctx_.palette.panel_border);
    ui::draw_text(ctx_, fonts_.regular, "Поиск: " + filter_ + "|", filter.x + 6.0f, filter.y + 4.0f,
                  ctx_.palette.text);

    func_hits_.clear();
    set_clip(ui::Rect{left.x, left.y + 42.0f, left.w, left.h - 42.0f});
    std::vector<std::size_t> shown;
    for (std::size_t i = 0; i < disasm_.functions.size(); ++i) {
        if (filter_.empty() || disasm_.functions[i].first.find(filter_) != std::string::npos) shown.push_back(i);
    }
    const float list_h = left.h - 42.0f;
    func_scroll_ = std::clamp(func_scroll_, 0.0f, std::max(0.0f, static_cast<float>(shown.size()) * 20.0f - list_h));
    float y = left.y + 42.0f - func_scroll_;
    for (std::size_t idx : shown) {
        const ui::Rect row{left.x, y, left.w, 20.0f};
        if (y + 20.0f >= left.y + 42.0f && y <= left.y + left.h) {
            const std::string text = hex_addr(disasm_.lines[disasm_.functions[idx].second].addr) + "  "
                + disasm_.functions[idx].first;
            if (ui::contains(row, ctx_.input.mouse_x, ctx_.input.mouse_y)) {
                ui::fill_rect(ctx_, row, ctx_.palette.button_hover);
            }
            ui::draw_text(ctx_, fonts_.mono, text, left.x + 10.0f, y + 2.0f, ctx_.palette.text);
            func_hits_.push_back({row, idx});
        }
        y += 20.0f;
    }
    clear_clip();

    ui::fill_rect(ctx_, right, ctx_.palette.window_bg);
    if (!has_disasm_) {
        const char* text = disasm_loading_ ? "Дизассемблер готовится..." : "Соберите проект (Ctrl+B), чтобы увидеть дизассемблер.";
        ui::draw_text(ctx_, fonts_.regular, text, right.x + kPad, right.y + kPad, ctx_.palette.text_dim);
        return;
    }
    const int visible = std::max(1, static_cast<int>(right.h / line_h));
    const int total = static_cast<int>(disasm_.lines.size());
    top_line_ = std::clamp(top_line_, 0, std::max(0, total - visible));
    set_clip(right);
    float ly = right.y;
    for (int i = top_line_; i < total && i < top_line_ + visible; ++i) {
        const analysis::DisasmLine& line = disasm_.lines[static_cast<std::size_t>(i)];
        if (line.label) {
            ui::draw_text(ctx_, fonts_.mono, line.text + ":", right.x + 12.0f, ly, ctx_.palette.accent);
        } else {
            ui::draw_text(ctx_, fonts_.mono, hex_addr(line.addr), right.x + 12.0f, ly, ctx_.palette.text_dim);
            ui::draw_text(ctx_, fonts_.mono, line.bytes, right.x + 130.0f, ly, ctx_.palette.text_dim);
            ui::draw_text(ctx_, fonts_.mono, line.text, right.x + 290.0f, ly, ctx_.palette.text);
        }
        ly += line_h;
    }
    clear_clip();
}

void AnalysisWindow::frame() {
    if (!window_) return;
    SDL_GetRenderOutputSize(renderer_, &width_, &height_);
    ctx_.screen_h = static_cast<float>(height_);
    SDL_SetRenderDrawColor(renderer_, ctx_.palette.window_bg.r, ctx_.palette.window_bg.g,
                           ctx_.palette.window_bg.b, 255);
    SDL_RenderClear(renderer_);
    ui::begin_frame(ctx_);
    draw_header();
    const ui::Rect area{0, kHeaderH, static_cast<float>(width_), static_cast<float>(height_) - kHeaderH - kStatusH};
    if (tab_ == kTabMemory) draw_memory(area);
    else draw_disasm(area);
    draw_status();
    ui::end_frame(ctx_);
    SDL_RenderPresent(renderer_);
    ctx_.input.pressed = false;
    ctx_.input.released = false;
}

bool AnalysisWindow::save_screenshot(const std::string& path) {
    if (!renderer_) return false;
    SDL_Surface* pixels = SDL_RenderReadPixels(renderer_, nullptr);
    if (!pixels) return false;
    const bool ok = SDL_SaveBMP(pixels, path.c_str());
    SDL_DestroySurface(pixels);
    return ok;
}

} // namespace ide
