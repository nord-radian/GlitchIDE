#include "svd_window.hpp"

#include <algorithm>
#include <cmath>

#include "svd_view.hpp"

namespace ide {

namespace {

constexpr float kHeaderH = 84.0f;
constexpr float kStatusH = 26.0f;
constexpr float kTreeW = 280.0f;
constexpr float kPad = 16.0f;
constexpr float kGroupH = 26.0f;
constexpr float kPeriphH = 40.0f;
constexpr float kRegH = 48.0f;
constexpr float kFieldH = 22.0f;
constexpr float kRegTitleH = 46.0f;

// Drops the last UTF-8 character.
void pop_char(std::string& s) {
    if (s.empty()) return;
    std::size_t cut = s.size() - 1;
    while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) --cut;
    s.erase(cut);
}

// The text cut with an ellipsis so that it fits into `max_w`.
std::string fit(TTF_Font* font, const std::string& text, float max_w) {
    if (ui::text_width(font, text) <= max_w) return text;
    std::string s = text;
    while (!s.empty() && ui::text_width(font, s + "…") > max_w) pop_char(s);
    return s + "…";
}

void clip(SDL_Renderer* r, const ui::Rect& area) {
    SDL_Rect c{static_cast<int>(area.x), static_cast<int>(area.y), static_cast<int>(area.w), static_cast<int>(area.h)};
    SDL_SetRenderClipRect(r, &c);
}

void unclip(SDL_Renderer* r) {
    SDL_SetRenderClipRect(r, nullptr);
}

} // namespace

bool SvdWindow::open(const ui::Palette& palette, const ui::Fonts& fonts) {
    if (window_) return true;
    window_ = SDL_CreateWindow("Glitch IDE - периферия (SVD)", width_, height_,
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
    tree_scroll_ = regs_scroll_ = fields_scroll_ = 0.0f;
    return true;
}

void SvdWindow::close() {
    if (renderer_) SDL_DestroyRenderer(renderer_);
    if (window_) SDL_DestroyWindow(window_);
    renderer_ = nullptr;
    window_ = nullptr;
}

void SvdWindow::set_device(svd::Device device, std::string target, std::string path) {
    device_ = std::move(device);
    target_ = std::move(target);
    path_ = std::move(path);
    peripheral_ = -1;
    register_ = -1;
    tree_scroll_ = regs_scroll_ = fields_scroll_ = 0.0f;
}

void SvdWindow::pick_peripheral(int index) {
    if (peripheral_ != index) regs_scroll_ = 0.0f;
    peripheral_ = index;
    register_ = -1;
    fields_scroll_ = 0.0f;
}

void SvdWindow::pick_register(int index) {
    if (register_ != index) fields_scroll_ = 0.0f;
    register_ = index;
}

void SvdWindow::select_peripheral(const std::string& name) {
    for (std::size_t i = 0; i < device_.peripherals.size(); ++i) {
        if (device_.peripherals[i].name == name) pick_peripheral(static_cast<int>(i));
    }
}

void SvdWindow::select_register(const std::string& name) {
    if (peripheral_ < 0) return;
    const std::vector<svd::Register>& regs = device_.peripherals[peripheral_].registers;
    for (std::size_t i = 0; i < regs.size(); ++i) {
        if (svdview::register_name(regs[i]) == name) pick_register(static_cast<int>(i));
    }
}

void SvdWindow::handle_event(const SDL_Event& raw) {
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
            tree_scroll_ = 0.0f;
            break;
        case SDL_EVENT_KEY_DOWN:
            if (e.key.key == SDLK_BACKSPACE) {
                pop_char(query_);
                tree_scroll_ = 0.0f;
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
            for (const Row& row : tree_rows_) {
                if (ui::contains(row.rect, e.button.x, e.button.y)) pick_peripheral(row.index);
            }
            for (const Row& row : reg_rows_) {
                if (ui::contains(row.rect, e.button.x, e.button.y)) pick_register(row.index);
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
            if (ui::contains(tree_area_, ctx_.input.mouse_x, ctx_.input.mouse_y)) {
                tree_scroll_ -= e.wheel.y * 40.0f;
            } else if (ui::contains(regs_area_, ctx_.input.mouse_x, ctx_.input.mouse_y)) {
                regs_scroll_ -= e.wheel.y * 40.0f;
            } else if (ui::contains(fields_area_, ctx_.input.mouse_x, ctx_.input.mouse_y)) {
                fields_scroll_ -= e.wheel.y * 40.0f;
            }
            break;
        default:
            break;
    }
}

bool SvdWindow::save_screenshot(const std::string& path) {
    if (!renderer_) return false;
    SDL_Surface* pixels = SDL_RenderReadPixels(renderer_, nullptr);
    if (!pixels) return false;
    const bool ok = SDL_SaveBMP(pixels, path.c_str());
    SDL_DestroySurface(pixels);
    return ok;
}

void SvdWindow::frame() {
    if (!window_) return;
    SDL_GetRenderOutputSize(renderer_, &width_, &height_);
    ctx_.screen_h = static_cast<float>(height_);
    SDL_SetRenderDrawColor(renderer_, ctx_.palette.window_bg.r, ctx_.palette.window_bg.g,
                           ctx_.palette.window_bg.b, 255);
    SDL_RenderClear(renderer_);
    ui::begin_frame(ctx_);
    draw_header();
    draw_tree();
    draw_registers();
    draw_fields();
    draw_status();
    ui::end_frame(ctx_);
    SDL_RenderPresent(renderer_);
    ctx_.input.pressed = false;
    ctx_.input.released = false;
}

void SvdWindow::draw_header() {
    const float w = static_cast<float>(width_);
    ui::fill_rect(ctx_, ui::Rect{0, 0, w, kHeaderH}, ctx_.palette.panel_bg);
    ui::draw_text(ctx_, fonts_.bold, "Периферия (SVD)", kPad, 12.0f, ctx_.palette.text);
    const std::string subtitle = device_.name.empty() ? target_ : device_.name + " · цель " + target_;
    ui::draw_text(ctx_, fonts_.regular, subtitle, kPad + 170.0f, 14.0f, ctx_.palette.text_dim);

    const ui::Rect field{kPad, 46.0f, 300.0f, 30.0f};
    ui::fill_rect(ctx_, field, ctx_.palette.window_bg);
    ui::stroke_rect(ctx_, field, ctx_.palette.panel_border);
    const std::string shown = query_.empty() ? std::string("поиск по имени периферии") : query_;
    ui::draw_text(ctx_, fonts_.regular, shown, field.x + 10.0f, field.y + 6.0f,
                  query_.empty() ? ctx_.palette.text_dim : ctx_.palette.text);

    const std::size_t found = svdview::filter_peripherals(device_, query_).size();
    ui::draw_text(ctx_, fonts_.regular,
                  "периферий: " + std::to_string(found) + " из " + std::to_string(device_.peripherals.size()),
                  field.x + field.w + 16.0f, 52.0f, ctx_.palette.text_dim);
    ui::draw_text(ctx_, fonts_.regular, "Esc — закрыть", w - kPad - 120.0f, 56.0f, ctx_.palette.text_dim);
}

void SvdWindow::draw_tree() {
    tree_rows_.clear();
    const float bottom = static_cast<float>(height_) - kStatusH;
    const float top = kHeaderH + 8.0f;
    tree_area_ = ui::Rect{0, kHeaderH, kTreeW, bottom - kHeaderH};
    ui::fill_rect(ctx_, ui::Rect{kTreeW, kHeaderH, 1.0f, bottom - kHeaderH}, ctx_.palette.panel_border);

    struct Line {
        int peripheral; // -1 for a group header
        std::string group;
        float y;
    };
    std::vector<Line> lines;
    std::string group;
    float y = 0.0f;
    const std::vector<std::size_t> shown = svdview::filter_peripherals(device_, query_);
    for (std::size_t i : shown) {
        const svd::Peripheral& p = device_.peripherals[i];
        const std::string g = p.group.empty() ? std::string("без группы") : p.group;
        if (lines.empty() || g != group) {
            group = g;
            lines.push_back(Line{-1, g, y});
            y += kGroupH;
        }
        lines.push_back(Line{static_cast<int>(i), "", y});
        y += kPeriphH;
    }
    const float visible = bottom - top;
    tree_scroll_ = std::clamp(tree_scroll_, 0.0f, std::max(0.0f, y - visible));

    clip(renderer_, tree_area_);
    for (const Line& l : lines) {
        const float ly = top + l.y - tree_scroll_;
        if (ly + kPeriphH < top || ly > bottom) continue;
        if (l.peripheral < 0) {
            ui::draw_text(ctx_, fonts_.bold, l.group, kPad, ly + 4.0f, ctx_.palette.text_dim);
            continue;
        }
        const svd::Peripheral& p = device_.peripherals[l.peripheral];
        const ui::Rect row{kPad, ly, kTreeW - 2 * kPad, kPeriphH - 4.0f};
        const bool chosen = l.peripheral == peripheral_;
        ui::fill_rect(ctx_, row, chosen ? ctx_.palette.button_active : ctx_.palette.panel_bg);
        if (chosen) ui::stroke_rect(ctx_, row, ctx_.palette.accent);
        ui::draw_text(ctx_, fonts_.regular, fit(fonts_.regular, p.name, row.w - 20.0f), row.x + 10.0f, row.y + 2.0f,
                      ctx_.palette.text);
        ui::draw_text(ctx_, fonts_.mono, svdview::hex(p.base, 32), row.x + 10.0f, row.y + 19.0f,
                      ctx_.palette.text_dim);
        tree_rows_.push_back(Row{row, l.peripheral});
    }
    unclip(renderer_);

    if (lines.empty()) {
        ui::draw_text(ctx_, fonts_.regular, "ничего не найдено", kPad, top + 4.0f, ctx_.palette.text_dim);
    }
}

void SvdWindow::draw_registers() {
    reg_rows_.clear();
    const float w = static_cast<float>(width_);
    const float bottom = static_cast<float>(height_) - kStatusH;
    const float split = register_ >= 0 ? bottom - std::floor((bottom - kHeaderH) / 2.0f) : bottom;
    const float x = kTreeW + 1.0f + kPad;
    const float right = w - kPad;
    regs_area_ = ui::Rect{kTreeW + 1.0f, kHeaderH, w - kTreeW - 1.0f, split - kHeaderH};
    fields_area_ = ui::Rect{kTreeW + 1.0f, split, w - kTreeW - 1.0f, bottom - split};
    if (register_ >= 0) {
        ui::fill_rect(ctx_, ui::Rect{kTreeW + 1.0f, split, w - kTreeW - 1.0f, 1.0f}, ctx_.palette.panel_border);
    }

    if (peripheral_ < 0 || peripheral_ >= static_cast<int>(device_.peripherals.size())) {
        ui::draw_text(ctx_, fonts_.regular, "Выберите периферию слева", x, kHeaderH + 8.0f, ctx_.palette.text_dim);
        return;
    }
    const svd::Peripheral& p = device_.peripherals[peripheral_];
    float y = kHeaderH + 8.0f;
    std::string head = p.name + "   база " + svdview::hex(p.base, 32);
    if (!p.group.empty()) head += "   группа " + p.group;
    if (!p.derived_from.empty()) head += "   наследует " + p.derived_from;
    ui::draw_text(ctx_, fonts_.bold, head, x, y, ctx_.palette.text);
    if (!p.description.empty()) {
        ui::draw_text(ctx_, fonts_.regular, fit(fonts_.regular, p.description, right - x), x, y + 20.0f,
                      ctx_.palette.text_dim);
    }

    const float top = kHeaderH + kRegTitleH;
    const float list_bottom = split - 4.0f;
    const float content = static_cast<float>(p.registers.size()) * kRegH;
    regs_scroll_ = std::clamp(regs_scroll_, 0.0f, std::max(0.0f, content - (list_bottom - top)));
    if (p.registers.empty()) {
        ui::draw_text(ctx_, fonts_.regular, "у периферии нет регистров", x, top + 4.0f, ctx_.palette.text_dim);
    }

    clip(renderer_, regs_area_);
    for (std::size_t i = 0; i < p.registers.size(); ++i) {
        const svd::Register& r = p.registers[i];
        const float ry = top + static_cast<float>(i) * kRegH - regs_scroll_;
        if (ry + kRegH < top || ry > list_bottom) continue;
        const ui::Rect row{x, ry, right - x, kRegH - 4.0f};
        const bool chosen = static_cast<int>(i) == register_;
        ui::fill_rect(ctx_, row, chosen ? ctx_.palette.button_active : ctx_.palette.panel_bg);
        if (chosen) ui::stroke_rect(ctx_, row, ctx_.palette.accent);
        ui::draw_text(ctx_, fonts_.mono, svdview::register_line(r), row.x + 10.0f, row.y + 3.0f, ctx_.palette.text);
        ui::draw_text(ctx_, fonts_.regular, fit(fonts_.regular, r.description, row.w - 20.0f), row.x + 10.0f,
                      row.y + 22.0f, ctx_.palette.text_dim);
        reg_rows_.push_back(Row{row, static_cast<int>(i)});
    }
    unclip(renderer_);
}

void SvdWindow::draw_fields() {
    if (peripheral_ < 0 || register_ < 0 || register_ >= static_cast<int>(device_.peripherals[peripheral_].registers.size())) {
        return;
    }
    const svd::Register& r = device_.peripherals[peripheral_].registers[register_];
    const svdview::Value value = svdview::register_value(r);
    const ui::Rect area = fields_area_;
    const float x = area.x + kPad;
    const float right = area.x + area.w - kPad;

    ui::draw_text(ctx_, fonts_.bold,
                  svdview::register_name(r) + "   значение " + svdview::hex(value.value, r.size) + "   " +
                      svdview::source_text(value),
                  x, area.y + 8.0f, ctx_.palette.text);
    const float col_name = x;
    const float col_bits = x + 170.0f;
    const float col_access = x + 260.0f;
    const float col_value = x + 350.0f;
    const float col_desc = x + 450.0f;
    const float head_y = area.y + 34.0f;
    ui::draw_text(ctx_, fonts_.regular, "поле", col_name, head_y, ctx_.palette.text_dim);
    ui::draw_text(ctx_, fonts_.regular, "биты", col_bits, head_y, ctx_.palette.text_dim);
    ui::draw_text(ctx_, fonts_.regular, "доступ", col_access, head_y, ctx_.palette.text_dim);
    ui::draw_text(ctx_, fonts_.regular, "значение", col_value, head_y, ctx_.palette.text_dim);
    ui::draw_text(ctx_, fonts_.regular, "описание", col_desc, head_y, ctx_.palette.text_dim);

    const std::vector<svd::FieldValue> fields = svd::decode(value.value, r);
    const float top = head_y + 24.0f;
    const float bottom = area.y + area.h;
    const float content = static_cast<float>(fields.size()) * kFieldH;
    fields_scroll_ = std::clamp(fields_scroll_, 0.0f, std::max(0.0f, content - (bottom - top)));
    if (fields.empty()) {
        ui::draw_text(ctx_, fonts_.regular, "у регистра нет полей", col_name, top, ctx_.palette.text_dim);
        return;
    }

    clip(renderer_, area);
    for (std::size_t i = 0; i < fields.size(); ++i) {
        const svd::FieldValue& f = fields[i];
        const float fy = top + static_cast<float>(i) * kFieldH - fields_scroll_;
        if (fy + kFieldH < top || fy > bottom) continue;
        ui::draw_text(ctx_, fonts_.mono, fit(fonts_.mono, f.name, col_bits - col_name - 10.0f), col_name, fy,
                      ctx_.palette.text);
        ui::draw_text(ctx_, fonts_.mono, svdview::field_bits(f.lsb, f.width), col_bits, fy, ctx_.palette.text);
        ui::draw_text(ctx_, fonts_.regular, f.access.empty() ? std::string("—") : f.access, col_access, fy,
                      ctx_.palette.text);
        ui::draw_text(ctx_, fonts_.mono, svdview::hex(f.value, f.width), col_value, fy, ctx_.palette.text);
        ui::draw_text(ctx_, fonts_.regular, fit(fonts_.regular, f.description, right - col_desc), col_desc, fy,
                      ctx_.palette.text_dim);
    }
    unclip(renderer_);
}

void SvdWindow::draw_status() {
    const float w = static_cast<float>(width_);
    const float y = static_cast<float>(height_) - kStatusH;
    ui::fill_rect(ctx_, ui::Rect{0, y, w, kStatusH}, ctx_.palette.panel_bg);
    std::string text = "Периферия не выбрана";
    if (peripheral_ >= 0 && peripheral_ < static_cast<int>(device_.peripherals.size())) {
        text = "Выбрано: " + device_.peripherals[peripheral_].name;
        if (register_ >= 0 && register_ < static_cast<int>(device_.peripherals[peripheral_].registers.size())) {
            text += " / " + svdview::register_name(device_.peripherals[peripheral_].registers[register_]);
        }
    }
    if (!path_.empty()) text += "   файл: " + path_;
    ui::draw_text(ctx_, fonts_.regular, fit(fonts_.regular, text, w - 2 * kPad), kPad, y + 5.0f, ctx_.palette.text_dim);
}

} // namespace ide
