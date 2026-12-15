#include "app.hpp"
#include "highlight.hpp"
#include "text_search.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>

namespace ide {
namespace {
// Lightweight outline for C/C++ even when a toolchain or clangd is unavailable.
// Ignore strings, comments and preprocessor lines. Only accept definitions.
std::vector<std::pair<std::string, code::Pos>> functions(const code::Buffer& buffer) {
    std::vector<std::pair<std::string, code::Pos>> result;
    const auto comments = code::comment_states(buffer.lines());
    const std::set<std::string> exclude{"if",     "for",     "while",    "switch",  "catch",
                                        "sizeof", "alignof", "noexcept", "decltype"};
    int parens = 0;
    std::string candidate, previous;
    code::Pos location{}, word{};
    for (int i = 0; i < buffer.line_count(); ++i) {
        auto line = buffer.line(i);
        for (auto span : code::highlight_line(line, comments[i])) {
            if (span.kind == code::Tok::Comment || span.kind == code::Tok::String ||
                span.kind == code::Tok::Preproc)
                std::fill(line.begin() + span.begin, line.begin() + span.end, ' ');
        }
        for (size_t j = 0; j < line.size();) {
            const auto c = static_cast<unsigned char>(line[j]);
            if (search::word_byte(c)) {
                const auto start = j++;
                while (j < line.size() && search::word_byte(line[j]))
                    ++j;
                previous = line.substr(start, j - start);
                word = {i, int(start)};
                continue;
            }
            ++j;
            if (std::isspace(c)) continue;
            if (c == '(' && parens++ == 0 && !previous.empty() && !exclude.count(previous)) {
                candidate = previous;
                location = word;
            }
            if (c == ')' && parens) --parens;
            if (!parens && (c == '{' || c == '}' || c == ';' || c == '=')) {
                if (c == '{' && !candidate.empty()) result.emplace_back(candidate, location);
                candidate.clear();
            }
            previous.clear();
        }
    }
    return result;
}

void field(ui::Context& ctx, ui::Rect rect, const ui::LineEdit& edit, bool focused) {
    ui::fill_rect(ctx, rect, ctx.palette.window_bg);
    ui::stroke_rect(ctx, rect, focused ? ctx.palette.accent : ctx.palette.panel_border);
    auto font = ctx.fonts->mono;
    const auto text = edit.text();
    auto width = [&](int col) { return ui::text_width(font, text.substr(0, col)); };
    const auto& buf = edit.buffer();
    const float caret = width(buf.caret().col);
    const float x = rect.x + 6 - std::max(0.f, caret - rect.w + 14);
    const SDL_Rect clip{int(rect.x + 2), int(rect.y + 1), int(rect.w - 4), int(rect.h - 2)};
    SDL_SetRenderClipRect(ctx.renderer, &clip);
    if (focused && buf.has_selection()) {
        auto [a, b] = buf.selection();
        ui::fill_rect(ctx, {x + width(a.col), rect.y + 3, width(b.col) - width(a.col), rect.h - 6},
                      ctx.palette.button_active);
    }
    ui::draw_text(ctx, font, text, x, rect.y + 4, ctx.palette.text);
    if (focused) ui::fill_rect(ctx, {x + caret, rect.y + 4, 1, rect.h - 8}, ctx.palette.accent);
    SDL_SetRenderClipRect(ctx.renderer, nullptr);
}
} // namespace

void App::reset_navigation() {
    close_find_bar();
    history_.clear();
    bookmarks_.clear();
    sidebar_matches_.clear();
    sidebar_status_.clear();
    sidebar_search_focus_ = false;
    sidebar_mode_ = SidebarMode::Project;
    discard_search_ = true;
    if (search_window_.is_open()) search_window_.close();
}

void App::remember_location() {
    if (file_path().empty()) return;
    Jump here{file_path(), current_editor().buf.caret()};
    if (!history_.empty() && history_.back().path == here.path && history_.back().pos == here.pos) return;
    history_.push_back(here);
    if (history_.size() > 100) history_.erase(history_.begin());
}

void App::jump_to(const Jump& jump) {
    if (!open_file(jump.path)) return;
    tree_.set_focus(false);
    current_editor().buf.set_caret(jump.pos, false);
    current_editor().reveal();
}

void App::go_back() {
    if (history_.empty()) return;
    const auto last = history_.back();
    history_.pop_back();
    jump_to(last);
}

void App::bookmark(bool toggle, bool previous) {
    if (!editor_active() || file_path().empty()) return;
    const Jump here{file_path(), current_editor().buf.caret()};
    const auto less = [](const Jump& a, const Jump& b) {
        return a.path == b.path ? a.pos.line < b.pos.line : a.path < b.path;
    };
    auto it = std::lower_bound(bookmarks_.begin(), bookmarks_.end(), here, less);
    const bool found = it != bookmarks_.end() && !less(here, *it);
    if (toggle) {
        if (found)
            bookmarks_.erase(it);
        else
            bookmarks_.insert(it, here);
        add_line(std::string(found ? "Снята закладка " : "Закладка ") + rel_path(here.path) + ":" +
                     std::to_string(here.pos.line + 1),
                 Kind::Info);
    } else if (!bookmarks_.empty()) {
        if (previous) {
            if (it == bookmarks_.begin()) it = bookmarks_.end();
            --it;
        } else {
            if (found) ++it;
            if (it == bookmarks_.end()) it = bookmarks_.begin();
        }
        remember_location();
        jump_to(*it);
    }
}

bool App::picker() const {
    return find_mode_ == FindMode::File || find_mode_ == FindMode::Symbol || find_mode_ == FindMode::Snippet;
}
bool App::replacing() const {
    return find_mode_ == FindMode::Replace || find_mode_ == FindMode::ProjectReplace;
}

void App::open_find_bar(FindMode mode) {
    if (!editor_active() && mode != FindMode::File && mode != FindMode::ProjectReplace) return;
    close_find_bar();
    tree_.set_focus(false);
    debug_panel_.blur();
    sidebar_search_focus_ = false;
    find_mode_ = mode;
    auto& buf = current_editor().buf;
    current_editor().hide_completions();
    auto selected = buf.selected_text();
    if (selected.find('\n') != std::string::npos) selected.clear();
    if (mode == FindMode::File) {
        for (const auto& entry : tree_.entries())
            if (!entry.dir && !entry.vendor)
                choices_.push_back({entry.rel, project_dir_ + "/" + entry.rel, {}});
    } else if (mode == FindMode::Symbol) {
        for (const auto& [name, pos] : functions(buf))
            choices_.push_back({name + "()   ·   " + std::to_string(pos.line + 1), {}, pos});
    } else if (mode == FindMode::Snippet) {
        choices_ = {{"if — условие", "if (condition) {\n    \n}", {}},
                    {"for — цикл", "for (int i = 0; i < count; ++i) {\n    \n}", {}},
                    {"while — цикл", "while (condition) {\n    \n}", {}},
                    {"switch — выбор",
                     "switch (value) {\n    case 0:\n        break;\n    default:\n        break;\n}",
                     {}},
                    {"struct — структура", "typedef struct {\n    \n} Name;", {}},
                    {"function — функция", "static void function(void) {\n    \n}", {}},
                    {"include — заголовок", "#include \"file.h\"", {}},
                    {"guard — защита заголовка", "#ifndef HEADER_H\n#define HEADER_H\n\n#endif", {}}};
    }
    const bool searching = mode == FindMode::Find || replacing();
    input_.set(searching ? (selected.empty() ? last_find_ : selected) : "", true);
    find_focus_replace_ = replacing() && !selected.empty();
    replacement_.set("", false);
    filter_choices();
}

void App::close_find_bar() {
    if (find_mode_ == FindMode::ProjectReplace) discard_search_ = true;
    if (find_mode_ == FindMode::Find || replacing()) last_find_ = input_.text();
    find_mode_ = FindMode::None;
    find_focus_replace_ = false;
    find_status_.clear();
    choices_.clear();
    filtered_.clear();
    choice_rows_.clear();
    preview_.reset();
}

void App::filter_choices() {
    choice_index_ = 0;
    filtered_.clear();
    const auto query = search::fold(input_.text());
    for (size_t i = 0; i < choices_.size(); ++i)
        if (query.empty() || search::fold(choices_[i].label).find(query) != std::string::npos)
            filtered_.push_back(i);
}

void App::choose() {
    if (filtered_.empty()) return;
    const auto choice = choices_[filtered_[choice_index_]];
    const auto mode = find_mode_;
    close_find_bar();
    if (mode == FindMode::File) {
        remember_location();
        open_file(choice.value);
    } else if (editor_active()) {
        auto& buf = current_editor().buf;
        if (mode == FindMode::Symbol) {
            remember_location();
            buf.set_caret(choice.pos, false);
        } else {
            const auto start = buf.selection().first;
            const auto& line = buf.line(start.line);
            const auto indent = line.substr(0, std::min(size_t(start.col), line.find_first_not_of(" \t")));
            std::string snippet;
            for (char c : choice.value) {
                snippet += c;
                if (c == '\n') snippet += indent;
            }
            buf.replace(start, buf.selection().second, snippet);
        }
        current_editor().reveal();
    }
}

void App::find_next(bool backwards) {
    const auto query = input_.text();
    if (query.empty()) {
        find_status_ = "Пустой запрос";
        return;
    }
    auto& buf = current_editor().buf;
    const auto needle = match_case_ ? query : search::fold(query);
    const auto start = backwards ? buf.selection().first : buf.selection().second;
    const int count = buf.line_count();
    for (int step = 0; step <= count; ++step) {
        const int line = (start.line + (backwards ? count - step : step)) % count;
        const auto& raw = buf.line(line);
        const auto hay = match_case_ ? raw : search::fold(raw);
        if (!step && backwards && start.col == 0) continue;
        const size_t from =
            backwards ? (step ? std::string::npos : size_t(start.col - 1)) : (step ? 0 : start.col);
        const auto pos = search::locate(hay, needle, from, whole_word_, backwards);
        if (pos == std::string::npos) continue;
        buf.set_caret({line, int(pos)}, false);
        buf.set_caret({line, int(pos + needle.size())}, true);
        current_editor().reveal();
        find_status_.clear();
        return;
    }
    find_status_ = "Не найдено";
}

void App::find_replace_one() {
    auto& buf = current_editor().buf;
    const auto query = input_.text();
    const auto selected = buf.selected_text();
    auto [a, b] = buf.selection();
    if (!query.empty() && (match_case_ ? query == selected : search::fold(query) == search::fold(selected)) &&
        (!whole_word_ || search::boundary(buf.line(a.line), a.col, query.size())))
        buf.replace(a, b, replacement_.text());
    find_next(false);
}

void App::find_replace_all() {
    auto& buf = current_editor().buf;
    auto text = buf.text();
    const int count = search::replace(text, input_.text(), replacement_.text(), match_case_, whole_word_);
    if (count) buf.replace_all(text);
    current_editor().reveal();
    find_status_ = "Замен: " + std::to_string(count);
}

void App::sidebar_search() { start_search(false); }

void App::start_search(bool replace) {
    auto& status = replace ? find_status_ : sidebar_status_;
    if (!has_project()) {
        status = "Нет проекта";
        return;
    }
    if (search_job_.valid()) {
        status = "Поиск ещё идёт";
        return;
    }
    Query q;
    q.root = project_dir_;
    q.replace = replace;
    q.term = replace ? input_.text() : sidebar_query_.text();
    if (q.term.empty()) {
        status = "Пустой запрос";
        return;
    }
    q.replacement = replace ? replacement_.text() : "";
    q.options.case_sensitive = replace ? match_case_ : sidebar_case_;
    q.options.whole_word = replace && whole_word_;
    q.options.preview = replace;
    for (const auto& tab : tabs_) {
        if (!tab.path.empty() && tab.vendor.empty() && in_project(tab.path))
            q.options.buffers[rel_path(tab.path)] = tab.editor->buf.text();
    }
    preview_.reset();
    discard_search_ = false;
    running_query_ = {q.root, q.term, q.replacement, {}, q.replace};
    running_query_.options.case_sensitive = q.options.case_sensitive;
    running_query_.options.whole_word = q.options.whole_word;
    status = "Поиск…";
    if (!replace) sidebar_matches_.clear();
    search_job_ = std::async(
        std::launch::async, [q = std::move(q)] { return search::search_project(q.root, q.term, q.options); });
}

void App::poll_search() {
    using namespace std::chrono_literals;
    if (!search_job_.valid() || search_job_.wait_for(0ms) != std::future_status::ready) return;
    auto& q = running_query_;
    auto& status = q.replace ? find_status_ : sidebar_status_;
    search::Result result;
    try {
        result = search_job_.get();
    } catch (const std::exception& e) {
        status = "Ошибка поиска";
        add_line(e.what(), Kind::Err);
        return;
    }
    if (discard_search_ || q.root != project_dir_) return;
    if (!q.replace) {
        sidebar_matches_ = std::move(result.matches);
        sidebar_search_offset_ = 0;
        sidebar_status_ =
            "Найдено: " + std::to_string(sidebar_matches_.size()) + (result.truncated ? "+" : "");
        return;
    }
    if (find_mode_ != FindMode::ProjectReplace || input_.text() != q.term ||
        replacement_.text() != q.replacement || match_case_ != q.options.case_sensitive ||
        whole_word_ != q.options.whole_word) {
        status.clear();
        return;
    }
    if (result.truncated) {
        status = "Слишком много совпадений. Уточните запрос";
        return;
    }
    if (result.matches.empty()) {
        status = "Не найдено";
        return;
    }
    choice_index_ = 0;
    status = std::to_string(result.matches.size()) + " замен в " + std::to_string(result.originals.size()) +
             " файлах   Ctrl+Enter — применить";
    preview_ = std::move(result);
}

void App::apply_preview() {
    if (!preview_ || !has_project()) return;
    const auto& q = running_query_;
    if (!q.replace || project_dir_ != q.root || input_.text() != q.term ||
        q.replacement != replacement_.text() || match_case_ != q.options.case_sensitive ||
        whole_word_ != q.options.whole_word)
        return;
    if (!hooks_.ask_yes_no("Заменить «" + q.term + "» на «" + q.replacement + "» в " +
                           std::to_string(preview_->originals.size()) +
                           " файлах? Правки останутся во вкладках без сохранения."))
        return;
    // Stage edits and check every snapshot before changing any buffer.
    std::vector<std::pair<int, std::string>> changes;
    const auto initial = active_tab_;
    std::string error;
    for (const auto& [rel, original] : preview_->originals) {
        const auto path = project_dir_ + "/" + rel;
        int idx = tab_index(path);
        if (idx < 0 && open_file(path)) idx = active_tab_;
        if (idx < 0 || !tabs_[idx].vendor.empty()) {
            error = "Не удалось открыть " + rel;
            break;
        }
        code::Buffer before;
        before.load(original);
        auto text = tabs_[idx].editor->buf.text();
        if (text != before.text()) {
            error = "Файл изменился. Повторите поиск: " + rel;
            break;
        }
        if (search::replace(text, q.term, q.replacement, match_case_, whole_word_))
            changes.emplace_back(idx, std::move(text));
    }
    if (initial >= 0) activate_tab(initial);
    if (!error.empty()) {
        preview_.reset();
        find_status_ = error;
        return;
    }
    for (const auto& [index, text] : changes)
        tabs_[index].editor->buf.replace_all(text);
    add_line("Изменено файлов: " + std::to_string(changes.size()) + ". Отмена — Ctrl+Z в каждой вкладке.",
             Kind::Info);
    close_find_bar();
}

void App::goto_line() {
    try {
        size_t used = 0;
        int line = std::stoi(input_.text(), &used);
        if (used != input_.text().size() || line < 1) {
            find_status_ = "Введите номер строки";
            return;
        }
        remember_location();
        current_editor().buf.set_caret({line - 1, 0}, false);
        current_editor().reveal();
        close_find_bar();
    } catch (const std::exception&) {
        find_status_ = "Введите номер строки";
    }
}

bool App::handle_find_event(const SDL_Event& e) {
    if (!find_bar_active()) return false;
    if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
        if (!ui::contains(find_box_, e.button.x, e.button.y)) {
            close_find_bar();
            return false;
        }
        if (replacing() && e.button.y < find_box_.y + 68)
            find_focus_replace_ = e.button.y >= find_box_.y + 34;
        for (const auto& [rect, index] : choice_rows_) {
            if (ui::contains(rect, e.button.x, e.button.y)) {
                choice_index_ = index;
                if (picker()) {
                    choose();
                    return true;
                }
                break;
            }
        }
        return true;
    }
    ui::LineEdit& edit = find_focus_replace_ ? replacement_ : input_;
    const auto before = edit.text();
    if (e.type == SDL_EVENT_TEXT_INPUT) {
        edit.insert(e.text.text);
    } else if (e.type == SDL_EVENT_KEY_DOWN) {
        const auto k = e.key.key;
        const auto mod = SDL_Keymod(e.key.mod);
        const bool ctrl = mod & SDL_KMOD_CTRL;
        const bool shift = mod & SDL_KMOD_SHIFT;
        if (k == SDLK_ESCAPE) {
            close_find_bar();
            return true;
        }
        if (k == SDLK_TAB && replacing()) {
            find_focus_replace_ = !find_focus_replace_;
            return true;
        }
        if ((picker() || preview_) &&
            (k == SDLK_UP || k == SDLK_DOWN || k == SDLK_PAGEUP || k == SDLK_PAGEDOWN)) {
            const int count = preview_ ? int(preview_->matches.size()) : int(filtered_.size());
            const int delta = k == SDLK_UP ? -1 : k == SDLK_DOWN ? 1 : k == SDLK_PAGEUP ? -6 : 6;
            choice_index_ = std::clamp(choice_index_ + delta, 0, std::max(0, count - 1));
            return true;
        }
        if (k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_F3) {
            if (picker())
                choose();
            else if (find_mode_ == FindMode::GoTo)
                goto_line();
            else if (find_mode_ == FindMode::Rename) {
                if (input_.text().empty()) {
                    find_status_ = "Введите новое имя";
                    return true;
                }
                const auto name = input_.text();
                close_find_bar();
                lsp_rename(name);
            } else if (find_mode_ == FindMode::ProjectReplace) {
                if (ctrl && preview_)
                    apply_preview();
                else if (!find_focus_replace_)
                    find_focus_replace_ = true;
                else
                    start_search(true);
            } else if (replacing() && ctrl)
                find_replace_all();
            else if (replacing() && find_focus_replace_ && k != SDLK_F3)
                find_replace_one();
            else
                find_next(shift);
            return true;
        }
        if ((mod & SDL_KMOD_ALT) && (k == SDLK_C || k == SDLK_W)) {
            if (k == SDLK_C)
                match_case_ = !match_case_;
            else
                whole_word_ = !whole_word_;
            preview_.reset();
            find_status_.clear();
            return true;
        }
        if (!edit.key(k, mod) && ctrl) {
            if (k == SDLK_TAB || k == SDLK_W || k == SDLK_N || k == SDLK_O) close_find_bar();
            return false;
        }
    } else
        return false;
    if (before != edit.text()) {
        find_status_.clear();
        preview_.reset();
        filter_choices();
    }
    return true;
}

void App::draw_find_bar() {
    if (!find_bar_active()) return;
    const auto& pal = ui_.palette;
    const bool project = find_mode_ == FindMode::ProjectReplace;
    const bool options = replacing() || find_mode_ == FindMode::Find;
    const float w = std::min(570.f, float(width_) - 24);
    const float x = std::max(8.f, std::min(layout_.editor.x + 8, width_ - w - 12));
    const float y = layout_.editor.y + 6;
    const float rows_y = y + (replacing() ? 70 : 38) + 24;
    const int count = preview_ ? int(preview_->matches.size()) : int(filtered_.size());
    const int rows = std::min({count, 9, std::max(1, int((height_ - rows_y - 32) / 24))});
    find_box_ = {x, y, w, rows_y - y + 24 * rows + 4};
    ui::fill_rect(ui_, find_box_, pal.panel_bg);
    ui::stroke_rect(ui_, find_box_, pal.panel_border);
    const char* label = "Найти";
    switch (find_mode_) {
    case FindMode::GoTo:
        label = "Строка";
        break;
    case FindMode::File:
        label = "Файл";
        break;
    case FindMode::Symbol:
        label = "Функция";
        break;
    case FindMode::Snippet:
        label = "Сниппет";
        break;
    case FindMode::Rename:
        label = "Имя";
        break;
    case FindMode::ProjectReplace:
        label = "Проект";
        break;
    default:
        break;
    }
    ui::draw_text(ui_, fonts_.regular, label, x + 9, y + 10, pal.text_dim);
    field(ui_, {x + 78, y + 5, w - (options ? 173 : 86), 28}, input_, !find_focus_replace_);
    if (options) {
        auto option = [&](float offset, const char* id, const char* title, bool& value) {
            if (ui::toggle_button(ui_, id, {x + w - offset, y + 5, 38, 28}, title, value)) {
                value = !value;
                preview_.reset();
                find_status_.clear();
                choice_rows_.clear();
            }
        };
        option(89, "match_case", "Aa", match_case_);
        option(47, "whole_word", "[w]", whole_word_);
    }
    if (replacing()) {
        ui::draw_text(ui_, fonts_.regular, "Замена", x + 9, y + 42, pal.text_dim);
        field(ui_, {x + 78, y + 37, w - 86, 28}, replacement_, find_focus_replace_);
    }
    std::string hint = find_status_;
    if (hint.empty()) {
        if (picker())
            hint = count ? "↑ ↓   Выбор     Enter   Открыть" : "Нет совпадений";
        else if (project)
            hint = "Tab   Сменить поле     Enter   Просмотр замен";
        else if (replacing())
            hint = "Tab   Сменить поле     Enter   Заменить     Ctrl+Enter   Все";
        else if (options)
            hint = "Enter   Вперёд     Shift+Enter   Назад     Alt+C   Регистр     Alt+W   Слово";
        else
            hint = "Enter   Применить     Esc   Отмена";
    }
    set_clip(find_box_);
    ui::draw_text(ui_, fonts_.regular, hint, x + 10, rows_y - 23, pal.text_dim);
    choice_rows_.clear();
    const int first = std::clamp(choice_index_ - rows / 2, 0, std::max(0, count - rows));
    for (int i = first; i < first + rows && (picker() || preview_); ++i) {
        const ui::Rect row{x + 4, rows_y + (i - first) * 24, w - 8, 24};
        choice_rows_.emplace_back(row, i);
        if (i == choice_index_) ui::fill_rect(ui_, row, pal.button_active);
        std::string text;
        if (preview_) {
            const auto& m = preview_->matches[i];
            auto after = m.text;
            search::replace(after, running_query_.term, running_query_.replacement, match_case_, whole_word_);
            text = m.file + ":" + std::to_string(m.line) + "  " + m.text + " → " + after;
        } else
            text = choices_[filtered_[i]].label;
        ui::draw_text(ui_, fonts_.regular, text, row.x + 6, row.y + 2,
                      i == choice_index_ ? pal.accent : pal.text);
    }
    clear_clip();
}
} // namespace ide
