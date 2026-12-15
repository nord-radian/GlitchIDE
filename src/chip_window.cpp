#include "chip_window.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>

namespace ide {

namespace {

constexpr float kHeaderH = 92.0f;
constexpr float kStatusH = 26.0f;
constexpr float kListW = 380.0f;
constexpr float kPad = 16.0f;
constexpr float kVendorH = 28.0f;
constexpr float kFamilyH = 24.0f;
constexpr float kChipH = 40.0f;

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// Drops the last UTF-8 character.
void pop_char(std::string& s) {
    if (s.empty()) return;
    std::size_t cut = s.size() - 1;
    while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) --cut;
    s.erase(cut);
}

std::string join(const std::vector<std::string>& items) {
    std::string out;
    for (const std::string& s : items) {
        if (!out.empty()) out += ", ";
        out += s;
    }
    return out;
}

} // namespace

bool ChipWindow::open(const ui::Palette& palette, const ui::Fonts& fonts) {
    if (window_) return true;
    window_ = SDL_CreateWindow("Glitch IDE - выбор чипа", width_, height_,
                               SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window_) return false;
    SDL_SetWindowMinimumSize(window_, 720, 420);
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
    query_.clear();
    selected_ = -1;
    scroll_ = 0.0f;
    return true;
}

void ChipWindow::close() {
    if (renderer_) SDL_DestroyRenderer(renderer_);
    if (window_) SDL_DestroyWindow(window_);
    renderer_ = nullptr;
    window_ = nullptr;
}

void ChipWindow::set_chips(std::vector<ChipCard> chips) {
    std::sort(chips.begin(), chips.end(), [](const ChipCard& a, const ChipCard& b) {
        if (a.vendor != b.vendor) return a.vendor < b.vendor;
        if (a.family != b.family) return a.family < b.family;
        return a.mcu < b.mcu;
    });
    chips_ = std::move(chips);
    selected_ = -1;
}

void ChipWindow::select(const std::string& name) {
    for (std::size_t i = 0; i < chips_.size(); ++i) {
        if (chips_[i].name == name) selected_ = static_cast<int>(i);
    }
}

bool ChipWindow::matches(const ChipCard& c) const {
    if (query_.empty()) return true;
    const std::string q = lower(query_);
    for (const std::string& field : {c.name, c.mcu, c.family, c.vendor}) {
        if (lower(field).find(q) != std::string::npos) return true;
    }
    return false;
}

void ChipWindow::handle_event(const SDL_Event& raw) {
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
            query_ += e.text.text;
            scroll_ = 0.0f;
            break;
        case SDL_EVENT_KEY_DOWN:
            if (e.key.key == SDLK_BACKSPACE) {
                pop_char(query_);
                scroll_ = 0.0f;
            } else if (e.key.key == SDLK_ESCAPE) {
                close_requested_ = true;
            }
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
            for (const Row& row : rows_) {
                if (row.chip >= 0 && ui::contains(row.rect, e.button.x, e.button.y)) selected_ = row.chip;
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
            if (ui::contains(ui::Rect{0, kHeaderH, kListW, static_cast<float>(height_)}, ctx_.input.mouse_x,
                             ctx_.input.mouse_y)) {
                scroll_ -= e.wheel.y * 40.0f;
            }
            break;
        default:
            break;
    }
}

bool ChipWindow::save_screenshot(const std::string& path) {
    if (!renderer_) return false;
    SDL_Surface* pixels = SDL_RenderReadPixels(renderer_, nullptr);
    if (!pixels) return false;
    const bool ok = SDL_SaveBMP(pixels, path.c_str());
    SDL_DestroySurface(pixels);
    return ok;
}

void ChipWindow::frame() {
    if (!window_) return;
    SDL_GetRenderOutputSize(renderer_, &width_, &height_);
    ctx_.screen_h = static_cast<float>(height_);
    SDL_SetRenderDrawColor(renderer_, ctx_.palette.window_bg.r, ctx_.palette.window_bg.g,
                           ctx_.palette.window_bg.b, 255);
    SDL_RenderClear(renderer_);
    ui::begin_frame(ctx_);
    draw_header();
    draw_list();
    draw_card();
    draw_status();
    ui::end_frame(ctx_);
    SDL_RenderPresent(renderer_);
    ctx_.input.pressed = false;
    ctx_.input.released = false;
}

void ChipWindow::draw_header() {
    const float w = static_cast<float>(width_);
    ui::fill_rect(ctx_, ui::Rect{0, 0, w, kHeaderH}, ctx_.palette.panel_bg);
    ui::draw_text(ctx_, fonts_.bold, "Выбор чипа", kPad, 12.0f, ctx_.palette.text);
    const ui::Rect field{kPad, 46.0f, 420.0f, 30.0f};
    ui::fill_rect(ctx_, field, ctx_.palette.window_bg);
    ui::stroke_rect(ctx_, field, ctx_.palette.panel_border);
    const std::string shown = query_.empty() ? std::string("поиск по партномеру, семейству, производителю") : query_;
    ui::draw_text(ctx_, fonts_.regular, shown, field.x + 10.0f, field.y + 6.0f,
                  query_.empty() ? ctx_.palette.text_dim : ctx_.palette.text);
    ui::draw_text(ctx_, fonts_.regular, "Esc — закрыть", w - kPad - 120.0f, 56.0f, ctx_.palette.text_dim);
}

void ChipWindow::draw_list() {
    rows_.clear();
    const float bottom = static_cast<float>(height_) - kStatusH;
    const float top = kHeaderH + 8.0f;
    std::string vendor, family;
    struct Line {
        int chip;
        std::string vendor;
        std::string family;
        bool vendor_line;
        bool family_line;
        float y;
    };
    std::vector<Line> lines;
    lines.reserve(chips_.size() * 2);
    float y = 0.0f;
    for (int i = 0; i < static_cast<int>(chips_.size()); ++i) {
        const ChipCard& c = chips_[static_cast<std::size_t>(i)];
        if (!matches(c)) continue;
        if (c.vendor != vendor) {
            vendor = c.vendor;
            family.clear();
            lines.push_back(Line{-1, c.vendor, "", true, false, y});
            y += kVendorH;
        }
        if (c.family != family) {
            family = c.family;
            lines.push_back(Line{-1, c.vendor, c.family, false, true, y});
            y += kFamilyH;
        }
        lines.push_back(Line{i, c.vendor, c.family, false, false, y});
        y += kChipH;
    }
    const float content_h = y;
    const float visible = bottom - top;
    scroll_ = std::clamp(scroll_, 0.0f, std::max(0.0f, content_h - visible));

    for (const Line& l : lines) {
        const float ly = top + l.y - scroll_;
        if (ly + kChipH < top || ly > bottom) continue;
        if (l.vendor_line) {
            ui::draw_text(ctx_, fonts_.bold, l.vendor, kPad, ly + 6.0f, ctx_.palette.text);
        } else if (l.family_line) {
            ui::draw_text(ctx_, fonts_.regular, l.family, kPad + 12.0f, ly + 3.0f, ctx_.palette.text_dim);
        } else {
            const ChipCard& c = chips_[static_cast<std::size_t>(l.chip)];
            const ui::Rect row{kPad + 12.0f, ly, kListW - 2 * kPad - 12.0f, kChipH - 4.0f};
            const bool chosen = l.chip == selected_;
            ui::fill_rect(ctx_, row, chosen ? ctx_.palette.button_active : ctx_.palette.panel_bg);
            if (chosen) ui::stroke_rect(ctx_, row, ctx_.palette.accent);
            ui::draw_text(ctx_, fonts_.regular, c.mcu, row.x + 10.0f, row.y + 3.0f, ctx_.palette.text);
            ui::draw_text(ctx_, fonts_.mono, c.core, row.x + 10.0f, row.y + 20.0f, ctx_.palette.text_dim);
            rows_.push_back(Row{row, l.chip});
        }
    }
    if (lines.empty()) {
        ui::draw_text(ctx_, fonts_.regular, "ничего не найдено", kPad, top + 4.0f, ctx_.palette.text_dim);
    }
}

void ChipWindow::draw_card() {
    const float x = kListW + kPad;
    const float w = static_cast<float>(width_) - x - kPad;
    const float top = kHeaderH + 8.0f;
    ui::fill_rect(ctx_, ui::Rect{kListW, kHeaderH, 1.0f, static_cast<float>(height_) - kHeaderH - kStatusH},
                  ctx_.palette.panel_border);
    if (selected_ < 0 || selected_ >= static_cast<int>(chips_.size())) {
        ui::draw_text(ctx_, fonts_.regular, "Выберите чип слева", x, top, ctx_.palette.text_dim);
        create_button_ = ui::Rect{0, 0, 0, 0};
        return;
    }
    const ChipCard& c = chips_[selected_];
    float y = top;
    ui::draw_text(ctx_, fonts_.bold, c.mcu, x, y, ctx_.palette.text);
    y += 30.0f;
    ui::draw_text(ctx_, fonts_.regular, c.vendor + " · " + c.family, x, y, ctx_.palette.text_dim);
    y += 24.0f;
    ui::draw_text(ctx_, fonts_.regular, "Ядро: " + c.core, x, y, ctx_.palette.text);
    y += 28.0f;
    ui::draw_text(ctx_, fonts_.bold, "Память", x, y, ctx_.palette.text_dim);
    y += 22.0f;
    for (const std::string& r : c.regions) {
        ui::draw_text(ctx_, fonts_.mono, r, x + 12.0f, y, ctx_.palette.text);
        y += 20.0f;
    }
    y += 10.0f;
    ui::draw_text(ctx_, fonts_.bold, "Программаторы", x, y, ctx_.palette.text_dim);
    y += 22.0f;
    ui::draw_text(ctx_, fonts_.regular, c.probes.empty() ? std::string("не указаны в описании чипа") : join(c.probes),
                  x + 12.0f, y, ctx_.palette.text);
    y += 28.0f;
    ui::draw_text(ctx_, fonts_.bold, "Инструменты", x, y, ctx_.palette.text_dim);
    y += 22.0f;
    ui::draw_text(ctx_, fonts_.regular, "SDK: " + c.sdk, x + 12.0f, y, ctx_.palette.text);
    y += 20.0f;
    ui::draw_text(ctx_, fonts_.regular, "Компилятор: " + c.toolchain, x + 12.0f, y, ctx_.palette.text);
    y += 28.0f;
    // Truncate long provenance to avoid overlap.
    std::string prov = "Источник: " + c.provenance;
    if (prov.size() > 90) prov = prov.substr(0, 87) + "...";
    ui::draw_text(ctx_, fonts_.regular, prov, x, y, ctx_.palette.text_dim);
    y += 28.0f;

    const float bottom = static_cast<float>(height_) - kStatusH;
    const float btn_y = std::min(y, bottom - 48.0f);
    create_button_ = ui::Rect{x, btn_y, 220.0f, 36.0f};
    if (ui::button(ctx_, "chip_create", create_button_, "Создать проект") && create_) {
        create_(c.name);
    }
}

void ChipWindow::draw_status() {
    const float w = static_cast<float>(width_);
    const float y = static_cast<float>(height_) - kStatusH;
    ui::fill_rect(ctx_, ui::Rect{0, y, w, kStatusH}, ctx_.palette.panel_bg);
    const std::string text = (selected_ >= 0 && selected_ < static_cast<int>(chips_.size()))
                                 ? "Выбран: " + chips_[selected_].name
                                 : std::string("Чип не выбран");
    ui::draw_text(ctx_, fonts_.regular, text, kPad, y + 5.0f, ctx_.palette.text_dim);
}

} // namespace ide
