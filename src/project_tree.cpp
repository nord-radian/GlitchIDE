#include "project_tree.hpp"

#include <algorithm>
#include <cmath>

namespace ide {

namespace {

constexpr float kHeaderH = 64.0f;
constexpr float kRowH = 24.0f;
constexpr float kIndent = 16.0f;
constexpr float kScrollW = 8.0f;
constexpr float kMenuW = 190.0f;
constexpr float kMenuRowH = 26.0f;
constexpr float kMenuSepH = 9.0f;
constexpr float kDragStart = 4.0f;
constexpr float kEditBarH = 28.0f;

std::string parent_of(const std::string& rel) {
    const auto slash = rel.rfind('/');
    return slash == std::string::npos ? std::string() : rel.substr(0, slash);
}

std::string base_of(const std::string& rel) {
    const auto slash = rel.rfind('/');
    return slash == std::string::npos ? rel : rel.substr(slash + 1);
}

std::string join(const std::string& folder, const std::string& name) {
    return folder.empty() ? name : folder + "/" + name;
}

void set_clip(ui::Context& ctx, ui::Rect r) {
    SDL_Rect c{static_cast<int>(r.x), static_cast<int>(r.y), static_cast<int>(r.w), static_cast<int>(r.h)};
    SDL_SetRenderClipRect(ctx.renderer, &c);
}

void clear_clip(ui::Context& ctx) {
    SDL_SetRenderClipRect(ctx.renderer, nullptr);
}

void draw_folder_icon(ui::Context& ctx, float x, float y, bool light) {
    const SDL_Color tab = light ? SDL_Color{208, 158, 66, 255} : SDL_Color{190, 150, 80, 255};
    const SDL_Color body = light ? SDL_Color{226, 180, 90, 255} : SDL_Color{210, 170, 96, 255};
    ui::fill_rounded_rect(ctx, ui::Rect{x, y + 3.0f, 6.0f, 3.0f}, 1.0f, tab);
    ui::fill_rounded_rect(ctx, ui::Rect{x, y + 5.0f, 14.0f, 10.0f}, 2.0f, body);
}

void draw_file_icon(ui::Context& ctx, float x, float y, SDL_Color color) {
    ui::stroke_rect(ctx, ui::Rect{x + 2.0f, y + 2.0f, 10.0f, 13.0f}, color);
}

void draw_chevron(ui::Context& ctx, float x, float y, bool open, SDL_Color color) {
    SDL_SetRenderDrawColor(ctx.renderer, color.r, color.g, color.b, color.a);
    if (open) {
        SDL_RenderLine(ctx.renderer, x, y + 3.0f, x + 4.0f, y + 7.0f);
        SDL_RenderLine(ctx.renderer, x + 4.0f, y + 7.0f, x + 8.0f, y + 3.0f);
    } else {
        SDL_RenderLine(ctx.renderer, x + 2.0f, y, x + 6.0f, y + 4.0f);
        SDL_RenderLine(ctx.renderer, x + 6.0f, y + 4.0f, x + 2.0f, y + 8.0f);
    }
}

// A line of text being typed: field with a frame, selection and a blinking caret.
void draw_field(ui::Context& ctx, const ui::Fonts& fonts, ui::Rect r, const ui::LineEdit& field) {
    const auto& pal = ctx.palette;
    ui::fill_rounded_rect(ctx, r, 4.0f, pal.button_bg);
    ui::stroke_rect(ctx, r, pal.accent);
    const std::string text = field.text();
    const float ty = r.y + (r.h - ui::text_height(fonts.regular)) / 2.0f;
    const code::Buffer& buf = field.buffer();
    const float x0 = r.x + 6.0f;
    set_clip(ctx, r);
    if (buf.has_selection()) {
        const auto sel = buf.selection();
        const std::string& line = buf.line(0);
        const float sx = x0 + ui::text_width(fonts.regular, line.substr(0, static_cast<std::size_t>(sel.first.col)));
        const float ex = x0 + ui::text_width(fonts.regular, line.substr(0, static_cast<std::size_t>(sel.second.col)));
        ui::fill_rect(ctx, ui::Rect{sx, r.y + 2.0f, ex - sx, r.h - 4.0f}, pal.button_active);
    }
    ui::draw_text(ctx, fonts.regular, text, x0, ty, pal.text);
    if ((SDL_GetTicks() / 500) % 2 == 0) {
        const std::string before = buf.line(0).substr(0, static_cast<std::size_t>(buf.caret().col));
        const float cx = x0 + ui::text_width(fonts.regular, before);
        ui::fill_rect(ctx, ui::Rect{cx, r.y + 4.0f, 1.5f, r.h - 8.0f}, pal.text);
    }
    clear_clip(ctx);
}

} // namespace

void ProjectTree::set_entries(std::vector<project::Entry> entries) {
    entries_ = std::move(entries);
    if (!selected_.empty() && find_entry(selected_) < 0) selected_.clear();
}

void ProjectTree::select(const std::string& path) {
    selected_ = path;
    expand_to(path);
}

void ProjectTree::moved(const std::string& from, const std::string& to) {
    auto remap = [&](std::string& p) {
        if (p == from) {
            p = to;
        } else if (p.rfind(from + "/", 0) == 0) {
            p = to + p.substr(from.size());
        }
    };
    std::set<std::string> next;
    for (std::string p : open_) {
        remap(p);
        next.insert(p);
    }
    open_ = std::move(next);
    remap(selected_);
}

void ProjectTree::removed(const std::string& path) {
    for (auto it = open_.begin(); it != open_.end();) {
        if (*it == path || it->rfind(path + "/", 0) == 0) {
            it = open_.erase(it);
        } else {
            ++it;
        }
    }
    if (selected_ == path || selected_.rfind(path + "/", 0) == 0) selected_.clear();
}

void ProjectTree::cancel() {
    end_edit();
    menu_.open = false;
    drag_ = Drag{};
}

std::vector<TreeRequest> ProjectTree::take_requests() {
    std::vector<TreeRequest> out;
    out.swap(requests_);
    return out;
}

int ProjectTree::find_entry(const std::string& rel) const {
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        if (entries_[i].rel == rel) return static_cast<int>(i);
    }
    return -1;
}

bool ProjectTree::exists(const std::string& rel) const {
    return find_entry(rel) >= 0;
}

bool ProjectTree::vendor(const std::string& rel) const {
    const int i = find_entry(rel);
    return i >= 0 && entries_[static_cast<std::size_t>(i)].vendor;
}

int ProjectTree::row_at(float x, float y) const {
    const float top = rect_.y + kHeaderH;
    if (!ui::contains(rect_, x, y) || y < top || y >= top + view_h_) return -1;
    for (std::size_t i = 0; i < rows_.size(); ++i) {
        if (ui::contains(rows_[i].rect, x, y)) return static_cast<int>(i);
    }
    return -1;
}

std::string ProjectTree::creation_folder() const {
    const int i = find_entry(selected_);
    if (i < 0 || vendor(selected_)) return {};
    return entries_[static_cast<std::size_t>(i)].dir ? selected_ : parent_of(selected_);
}

void ProjectTree::toggle(const std::string& rel) {
    if (open_.count(rel)) {
        open_.erase(rel);
    } else {
        open_.insert(rel);
    }
}

void ProjectTree::expand_to(const std::string& rel) {
    std::string folder = parent_of(rel);
    while (!folder.empty()) {
        open_.insert(folder);
        folder = parent_of(folder);
    }
}

void ProjectTree::begin_create(const std::string& folder, bool dir) {
    end_edit();
    edit_.active = true;
    edit_.rename = false;
    edit_.dir = dir;
    edit_.folder = folder;
    edit_.original.clear();
    edit_.field.set("");
    if (!folder.empty()) open_.insert(folder);
    focused_ = true;
}

void ProjectTree::begin_rename(int entry) {
    const project::Entry& e = entries_[static_cast<std::size_t>(entry)];
    if (project::locked(e.rel) || e.vendor) return;
    end_edit();
    edit_.active = true;
    edit_.rename = true;
    edit_.dir = e.dir;
    edit_.original = e.rel;
    edit_.field.set(e.name, true);
    focused_ = true;
}

void ProjectTree::end_edit() {
    edit_.active = false;
    edit_.field.set("");
    error_.clear();
}

void ProjectTree::commit_edit() {
    const std::string name = edit_.field.text();
    if (!project::valid_name(name)) {
        error_ = "Недопустимое имя";
        return;
    }
    const std::string folder = edit_.rename ? parent_of(edit_.original) : edit_.folder;
    const std::string rel = join(folder, name);
    if (edit_.rename && rel == edit_.original) {
        end_edit();
        return;
    }
    if (exists(rel)) {
        error_ = "Уже есть «" + name + "»";
        return;
    }
    TreeRequest r;
    r.name = name;
    if (edit_.rename) {
        r.kind = TreeRequest::Kind::Rename;
        r.path = edit_.original;
    } else {
        r.kind = TreeRequest::Kind::Create;
        r.dir = edit_.dir;
        r.path = edit_.folder;
    }
    requests_.push_back(r);
    end_edit();
}

void ProjectTree::open_menu(float x, float y, int entry) {
    menu_.open = true;
    menu_.x = x;
    menu_.y = y;
    menu_.items.clear();
    if (entry < 0) {
        menu_.target.clear();
        menu_.target_dir = true;
        menu_.items = {{"Новый файл", "file"}, {"Новая папка", "dir"}};
        return;
    }
    const project::Entry& e = entries_[static_cast<std::size_t>(entry)];
    menu_.target = e.rel;
    menu_.target_dir = e.dir;
    if (e.vendor) {
        // Read-only: files open, folders have nothing to offer.
        menu_.open = !e.dir;
        menu_.items = {{"Открыть", "open"}};
        return;
    }
    if (e.dir) {
        menu_.items = {{"Новый файл", "file"}, {"Новая папка", "dir"}};
    } else {
        menu_.items = {{"Открыть", "open"}};
    }
    if (!project::locked(e.rel)) {
        menu_.items.push_back({"", ""});
        menu_.items.push_back({"Переименовать", "rename"});
        menu_.items.push_back({"Удалить", "remove"});
    }
}

void ProjectTree::run_menu(const std::string& action) {
    const std::string target = menu_.target;
    const std::string folder = menu_.target_dir ? target : parent_of(target);
    menu_.open = false;
    if (action == "file") {
        begin_create(folder, false);
    } else if (action == "dir") {
        begin_create(folder, true);
    } else if (action == "open") {
        request(TreeRequest::Kind::Open, target);
    } else if (action == "rename") {
        const int i = find_entry(target);
        if (i >= 0) begin_rename(i);
    } else if (action == "remove") {
        request(TreeRequest::Kind::Remove, target);
    }
}

void ProjectTree::click_row(int row) {
    const int e = rows_[static_cast<std::size_t>(row)].entry;
    if (e < 0) return;
    const project::Entry& en = entries_[static_cast<std::size_t>(e)];
    selected_ = en.rel;
    if (en.dir) {
        toggle(en.rel);
    } else {
        request(TreeRequest::Kind::Open, en.rel);
    }
}

bool ProjectTree::drop_allowed(const std::string& from, const std::string& folder) const {
    if (from.empty() || project::locked(from) || vendor(from) || vendor(folder)) return false;
    if (parent_of(from) == folder) return false;
    if (folder == from || folder.rfind(from + "/", 0) == 0) return false;
    return !exists(join(folder, base_of(from)));
}

void ProjectTree::update_drop(float x, float y) {
    drag_.valid = false;
    drag_.target.clear();
    const int row = row_at(x, y);
    if (row >= 0) {
        const int e = rows_[static_cast<std::size_t>(row)].entry;
        if (e < 0) return;
        const project::Entry& en = entries_[static_cast<std::size_t>(e)];
        drag_.target = en.dir ? en.rel : parent_of(en.rel);
    } else if (ui::contains(rect_, x, y) && y >= rect_.y + kHeaderH) {
        drag_.target.clear();
    } else {
        return;
    }
    drag_.valid = drop_allowed(drag_.path, drag_.target);
}

void ProjectTree::request(TreeRequest::Kind kind, const std::string& path) {
    TreeRequest r;
    r.kind = kind;
    r.path = path;
    requests_.push_back(r);
}

void ProjectTree::move_selection(int step) {
    std::vector<int> visible;
    for (const Row& r : rows_) {
        if (r.entry >= 0) visible.push_back(r.entry);
    }
    if (visible.empty()) return;
    int pos = -1;
    for (std::size_t i = 0; i < visible.size(); ++i) {
        if (entries_[static_cast<std::size_t>(visible[i])].rel == selected_) pos = static_cast<int>(i);
    }
    const int next = pos < 0 ? 0 : std::clamp(pos + step, 0, static_cast<int>(visible.size()) - 1);
    selected_ = entries_[static_cast<std::size_t>(visible[static_cast<std::size_t>(next)])].rel;
    // Keep the selected line on screen.
    for (std::size_t i = 0; i < rows_.size(); ++i) {
        if (rows_[i].entry == visible[static_cast<std::size_t>(next)]) {
            const float top = static_cast<float>(i) * kRowH;
            if (top < scroll_) scroll_ = top;
            if (top + kRowH > scroll_ + view_h_) scroll_ = top + kRowH - view_h_;
            break;
        }
    }
}

void ProjectTree::scroll_to(float y) {
    const float range = content_h_ - view_h_;
    if (range <= 0.0f) return;
    const float track_y = rect_.y + kHeaderH + 2.0f;
    const float track_h = view_h_ - 4.0f;
    const float t = (y - track_y) / track_h;
    scroll_ = std::clamp(t * range, 0.0f, range);
}

bool ProjectTree::mouse_down(float x, float y, int button) {
    if (menu_.open) {
        if (button == SDL_BUTTON_LEFT) {
            for (const MenuRow& m : menu_rows_) {
                if (ui::contains(m.rect, x, y)) {
                    run_menu(m.action);
                    return true;
                }
            }
        }
        menu_.open = false;
    }
    if (!ui::contains(rect_, x, y)) {
        if (edit_.active) end_edit();
        return false;
    }
    focused_ = true;
    if (y < rect_.y + kHeaderH) return true;
    if (button == SDL_BUTTON_RIGHT) {
        const int row = row_at(x, y);
        const int entry = row >= 0 ? rows_[static_cast<std::size_t>(row)].entry : -1;
        open_menu(x, y, entry);
        return true;
    }
    if (button != SDL_BUTTON_LEFT) return true;
    if (content_h_ > view_h_ && x >= rect_.x + rect_.w - kScrollW) {
        scroll_drag_ = true;
        scroll_to(y);
        return true;
    }
    const int row = row_at(x, y);
    if (row < 0) return true;
    const int entry = rows_[static_cast<std::size_t>(row)].entry;
    if (entry < 0) return true;
    if (edit_.active) end_edit();
    drag_ = Drag{};
    drag_.pressed = true;
    drag_.start_x = x;
    drag_.start_y = y;
    drag_.path = entries_[static_cast<std::size_t>(entry)].rel;
    return true;
}

bool ProjectTree::mouse_up(float x, float y, int button) {
    if (scroll_drag_) {
        scroll_drag_ = false;
        return true;
    }
    if (button != SDL_BUTTON_LEFT) return false;
    if (drag_.active) {
        if (drag_.valid) {
            TreeRequest r;
            r.kind = TreeRequest::Kind::Move;
            r.path = drag_.path;
            r.target = drag_.target;
            requests_.push_back(r);
        }
        drag_ = Drag{};
        return true;
    }
    if (drag_.pressed) {
        const int row = row_at(x, y);
        const bool same = row >= 0 && rows_[static_cast<std::size_t>(row)].entry >= 0
            && entries_[static_cast<std::size_t>(rows_[static_cast<std::size_t>(row)].entry)].rel == drag_.path;
        drag_ = Drag{};
        if (same) click_row(row);
        return true;
    }
    return false;
}

bool ProjectTree::mouse_move(float x, float y) {
    if (scroll_drag_) {
        scroll_to(y);
        return true;
    }
    if (!drag_.pressed) return false;
    if (!drag_.active) {
        const float dx = x - drag_.start_x;
        const float dy = y - drag_.start_y;
        if (dx * dx + dy * dy < kDragStart * kDragStart) return false;
        if (project::locked(drag_.path) || vendor(drag_.path)) return false;
        drag_.active = true;
    }
    drag_.x = x;
    drag_.y = y;
    update_drop(x, y);
    return true;
}

bool ProjectTree::wheel(float x, float y, float lines) {
    if (!ui::contains(rect_, x, y)) return false;
    scroll_ -= lines * kRowH * 3.0f;
    return true;
}

bool ProjectTree::key(SDL_Keycode key, SDL_Keymod mod) {
    if (edit_.active) {
        if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
            commit_edit();
        } else if (key == SDLK_ESCAPE) {
            end_edit();
        } else {
            edit_.field.key(key, mod);
        }
        return true;
    }
    if (key == SDLK_ESCAPE) {
        if (menu_.open || drag_.pressed) {
            cancel();
            return true;
        }
        return false;
    }
    if (!focused_) return false;
    const int i = find_entry(selected_);
    switch (key) {
        case SDLK_UP:
            move_selection(-1);
            return true;
        case SDLK_DOWN:
            move_selection(1);
            return true;
        case SDLK_RIGHT:
            if (i >= 0 && entries_[static_cast<std::size_t>(i)].dir) {
                if (open_.count(selected_)) {
                    move_selection(1);
                } else {
                    open_.insert(selected_);
                }
            }
            return true;
        case SDLK_LEFT:
            if (i >= 0) {
                if (entries_[static_cast<std::size_t>(i)].dir && open_.count(selected_)) {
                    open_.erase(selected_);
                } else if (entries_[static_cast<std::size_t>(i)].depth > 0) {
                    selected_ = parent_of(selected_);
                }
            }
            return true;
        case SDLK_RETURN:
        case SDLK_KP_ENTER:
            if (i >= 0) {
                if (entries_[static_cast<std::size_t>(i)].dir) {
                    toggle(selected_);
                } else {
                    request(TreeRequest::Kind::Open, selected_);
                }
            }
            return true;
        case SDLK_F2:
            if (i >= 0) begin_rename(i);
            return true;
        case SDLK_DELETE:
            if (i >= 0 && !project::locked(selected_) && !vendor(selected_)) request(TreeRequest::Kind::Remove, selected_);
            return true;
        default:
            return false;
    }
}

bool ProjectTree::text(const char* utf8) {
    if (!edit_.active) return false;
    edit_.field.insert(utf8);
    error_.clear();
    return true;
}

void ProjectTree::draw(ui::Context& ctx, const ui::Fonts& fonts, ui::Rect r, const std::string& title,
                       const std::string& open_rel) {
    rect_ = r;
    const auto& pal = ctx.palette;
    const bool light = ui::is_light_palette(pal);
    ui::fill_rect(ctx, r, pal.panel_bg);

    ui::draw_text(ctx, fonts.bold, title, r.x + 14.0f, r.y + 10.0f, pal.text);
    file_button_ = ui::Rect{r.x + 10.0f, r.y + 34.0f, 92.0f, 24.0f};
    dir_button_ = ui::Rect{r.x + 110.0f, r.y + 34.0f, 92.0f, 24.0f};
    if (ui::button(ctx, "tree.file", file_button_, "+ Файл")) begin_create(creation_folder(), false);
    if (ui::button(ctx, "tree.dir", dir_button_, "+ Папка")) begin_create(creation_folder(), true);
    ui::separator(ctx, ui::Rect{r.x, r.y + kHeaderH - 1.0f, r.w, 1.0f});

    // Lines in the order they are drawn; closed folders hide their contents.
    std::vector<Line> lines;
    if (edit_.active && !edit_.rename && edit_.folder.empty()) lines.push_back(Line{-1, 0});
    int hidden_below = -1;
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        const project::Entry& e = entries_[i];
        if (hidden_below >= 0 && e.depth > hidden_below) continue;
        hidden_below = -1;
        lines.push_back(Line{static_cast<int>(i), e.depth});
        if (e.dir && !open_.count(e.rel)) {
            hidden_below = e.depth;
        } else if (e.dir && edit_.active && !edit_.rename && edit_.folder == e.rel) {
            lines.push_back(Line{-1, e.depth + 1});
        }
    }

    const float top = r.y + kHeaderH;
    view_h_ = r.h - kHeaderH;
    content_h_ = static_cast<float>(lines.size()) * kRowH;
    scroll_ = std::clamp(scroll_, 0.0f, std::max(0.0f, content_h_ - view_h_));
    const float text_right = r.x + r.w - kScrollW - 8.0f;
    rows_.clear();
    set_clip(ctx, ui::Rect{r.x, top, r.w, view_h_});
    for (std::size_t li = 0; li < lines.size(); ++li) {
        const Line& ln = lines[li];
        const float y = top + static_cast<float>(li) * kRowH - scroll_;
        const ui::Rect row{r.x, y, r.w - kScrollW, kRowH};
        rows_.push_back(Row{row, ln.entry});
        if (y + kRowH < top || y > top + view_h_) continue;

        const bool is_new = ln.entry < 0;
        const project::Entry* e = is_new ? nullptr : &entries_[static_cast<std::size_t>(ln.entry)];
        const bool renaming = e && edit_.active && edit_.rename && edit_.original == e->rel;
        const bool selected = e && e->rel == selected_;
        const bool drop_here = e && drag_.active && drag_.valid && e->rel == drag_.target;
        const bool hover = !is_new && ui::contains(row, ctx.input.mouse_x, ctx.input.mouse_y);
        if (selected) {
            ui::fill_rect(ctx, row, pal.button_active);
        } else if (hover) {
            ui::fill_rect(ctx, row, pal.button_hover);
        }
        if (drop_here) ui::stroke_rect(ctx, row, pal.accent);
        if (e && !e->dir && e->rel == open_rel) {
            ui::fill_rect(ctx, ui::Rect{r.x, y, 3.0f, kRowH}, pal.accent);
        }

        const float base = r.x + 8.0f + static_cast<float>(ln.depth) * kIndent;
        const bool is_dir = is_new ? edit_.dir : e->dir;
        if (e && e->dir) draw_chevron(ctx, base, y + 7.0f, open_.count(e->rel) > 0, pal.text_dim);
        if (is_dir) {
            draw_folder_icon(ctx, base + 14.0f, y, light);
        } else {
            const auto ext = e ? e->name.substr(e->name.find_last_of('.') + 1) : std::string{};
            const bool source = ext == "c" || ext == "cpp";
            const bool header = ext == "h" || ext == "hpp";
            if (source || header || ext == "ini") {
                const auto color = source ? pal.link : header ? pal.accent : pal.text_dim;
                ui::draw_text(ctx, fonts.bold, source ? "C" : header ? "H" : "#", base + 16, y + 4, color);
            } else draw_file_icon(ctx, base + 14.0f, y, pal.text_dim);
        }
        const float name_x = base + 34.0f;
        if (is_new || renaming) {
            draw_field(ctx, fonts, ui::Rect{name_x, y + 2.0f, text_right - name_x, kRowH - 4.0f}, edit_.field);
        } else {
            const SDL_Color name_color = selected ? pal.accent : (e->vendor ? pal.text_dim : pal.text);
            ui::draw_text(ctx, fonts.regular, e->name, name_x, y + 4.0f, name_color);
            if (e->vendor && e->depth == 0) {
                ui::draw_text(ctx, fonts.regular, "только чтение",
                              name_x + ui::text_width(fonts.regular, e->name) + 10.0f, y + 4.0f, pal.text_dim);
            }
        }
    }
    clear_clip(ctx);

    if (content_h_ > view_h_) {
        const float track_y = top + 2.0f;
        const float track_h = view_h_ - 4.0f;
        const float thumb_h = std::max(24.0f, track_h * view_h_ / content_h_);
        const float range = content_h_ - view_h_;
        const float thumb_y = track_y + (track_h - thumb_h) * (scroll_ / range);
        ui::fill_rounded_rect(ctx, ui::Rect{r.x + r.w - kScrollW + 2.0f, thumb_y, kScrollW - 4.0f, thumb_h},
                              3.0f, pal.button_pressed);
    }
    if (entries_.empty()) {
        ui::draw_text(ctx, fonts.regular, "Проект пуст", r.x + 14.0f, top + 10.0f, pal.text_dim);
    }

    if (edit_.active) {
        const ui::Rect bar{r.x, r.y + r.h - kEditBarH, r.w, kEditBarH};
        ui::fill_rect(ctx, bar, pal.popup_bg);
        ui::fill_rect(ctx, ui::Rect{bar.x, bar.y, bar.w, 1.0f}, pal.panel_border);
        const SDL_Color red = light ? SDL_Color{180, 0, 0, 255} : SDL_Color{240, 110, 110, 255};
        if (!error_.empty()) {
            ui::draw_text(ctx, fonts.regular, error_, bar.x + 12.0f, bar.y + 6.0f, red);
        } else {
            ui::draw_text(ctx, fonts.regular, "Enter — сохранить, Esc — отмена", bar.x + 12.0f, bar.y + 6.0f,
                          pal.text_dim);
        }
    }
}

void ProjectTree::draw_overlay(ui::Context& ctx, const ui::Fonts& fonts) {
    const auto& pal = ctx.palette;
    menu_rows_.clear();
    if (menu_.open) {
        float h = 12.0f;
        for (const auto& item : menu_.items) h += item.first.empty() ? kMenuSepH : kMenuRowH;
        float x = std::clamp(menu_.x, rect_.x + 4.0f, rect_.x + rect_.w - kMenuW - 4.0f);
        float y = menu_.y;
        if (y + h > ctx.screen_h) y = std::max(0.0f, y - h);
        const ui::Rect box{x, y, kMenuW, h};
        ui::fill_rounded_rect(ctx, box, 6.0f, pal.popup_border);
        ui::fill_rounded_rect(ctx, ui::Rect{x + 1.0f, y + 1.0f, kMenuW - 2.0f, h - 2.0f}, 5.0f, pal.popup_bg);
        float iy = y + 6.0f;
        for (const auto& item : menu_.items) {
            if (item.first.empty()) {
                ui::fill_rect(ctx, ui::Rect{x + 10.0f, iy + 4.0f, kMenuW - 20.0f, 1.0f}, pal.panel_border);
                iy += kMenuSepH;
                continue;
            }
            const ui::Rect row{x + 4.0f, iy, kMenuW - 8.0f, kMenuRowH};
            if (ui::contains(row, ctx.input.mouse_x, ctx.input.mouse_y)) {
                ui::fill_rounded_rect(ctx, row, 4.0f, pal.button_hover);
            }
            ui::draw_text(ctx, fonts.regular, item.first, row.x + 10.0f,
                          row.y + (row.h - ui::text_height(fonts.regular)) / 2.0f, pal.text);
            menu_rows_.push_back(MenuRow{row, item.first, item.second});
            iy += kMenuRowH;
        }
    }
    if (drag_.active) {
        const std::string name = base_of(drag_.path);
        const float w = ui::text_width(fonts.regular, name) + 28.0f;
        const ui::Rect ghost{drag_.x + 14.0f, drag_.y + 10.0f, w, 24.0f};
        ui::fill_rounded_rect(ctx, ghost, 5.0f, pal.popup_border);
        ui::fill_rounded_rect(ctx, ui::Rect{ghost.x + 1.0f, ghost.y + 1.0f, w - 2.0f, 22.0f}, 4.0f, pal.popup_bg);
        ui::draw_text(ctx, fonts.regular, name, ghost.x + 14.0f,
                      ghost.y + (ghost.h - ui::text_height(fonts.regular)) / 2.0f, pal.text);
    }
}

} // namespace ide
