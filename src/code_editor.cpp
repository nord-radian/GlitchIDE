#include "code_editor.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <cctype>

#include "highlight.hpp"

namespace code {

namespace {

constexpr float kPad = 8.0f;
constexpr float kFoldW = 14.0f;
constexpr float kMarkW = 14.0f; // gutter column for breakpoints, left of the line numbers

bool is_cont(unsigned char c) { return (c & 0xC0) == 0x80; }

constexpr int kTabWidth = 4;

// Visual column of a byte offset: characters take one cell, tabs go to the next tab stop.
int visual_col(const std::string& s, int byte_col) {
    int vis = 0;
    for (int i = 0; i < byte_col && i < static_cast<int>(s.size()); ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c == '\t') {
            vis += kTabWidth - vis % kTabWidth;
        } else if (!is_cont(c)) {
            ++vis;
        }
    }
    return vis;
}

// Text of a piece of a line with tabs replaced by spaces, for a piece that starts at visual column `start`.
std::string expand_tabs(const std::string& piece, int start) {
    std::string out;
    int vis = start;
    for (char ch : piece) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c == '\t') {
            const int n = kTabWidth - vis % kTabWidth;
            out.append(static_cast<std::size_t>(n), ' ');
            vis += n;
        } else {
            out += ch;
            if (!is_cont(c)) ++vis;
        }
    }
    return out;
}

SDL_Color with_alpha(SDL_Color c, Uint8 a) {
    c.a = a;
    return c;
}

SDL_Color syntax_color(Tok kind, bool light, const ui::Palette& p) {
    if (light) {
        switch (kind) {
            case Tok::Keyword: return SDL_Color{118, 47, 150, 255};
            case Tok::Type: return SDL_Color{0, 102, 111, 255};
            case Tok::Comment: return SDL_Color{65, 107, 76, 255};
            case Tok::String: return SDL_Color{161, 67, 25, 255};
            case Tok::Number: return SDL_Color{143, 72, 10, 255};
            case Tok::Preproc: return SDL_Color{34, 86, 164, 255};
            default: return p.text;
        }
    }
    switch (kind) {
        case Tok::Keyword: return SDL_Color{212, 154, 250, 255};
        case Tok::Type: return SDL_Color{100, 211, 199, 255};
        case Tok::Comment: return SDL_Color{133, 171, 141, 255};
        case Tok::String: return SDL_Color{239, 177, 133, 255};
        case Tok::Number: return SDL_Color{241, 202, 125, 255};
        case Tok::Preproc: return SDL_Color{125, 185, 245, 255};
        default: return p.text;
    }
}

} // namespace

void Editor::set_font(TTF_Font* mono) {
    font_ = mono;
    int w = 0, h = 0;
    TTF_GetStringSize(mono, "0", 1, &w, &h);
    advance_ = static_cast<float>(w);
    line_h_ = static_cast<float>(TTF_GetFontLineSkip(mono));
}

int Editor::page_lines() const {
    return std::max(1, static_cast<int>(view_.h / line_h_) - 1);
}

float Editor::text_x() const {
    return view_.x + gutter_w_ + kPad;
}

int Editor::column_of(const std::string& line, float x) const {
    const int target = std::max(0, static_cast<int>(std::lround((x - text_x()) / advance_)));
    const int n = static_cast<int>(line.size());
    int col = 0;
    int vis = 0;
    while (col < n) {
        const unsigned char c = static_cast<unsigned char>(line[col]);
        const int width = c == '\t' ? kTabWidth - vis % kTabWidth : 1;
        if (target < vis + (width + 1) / 2) break;
        vis += width;
        ++col;
        while (col < n && is_cont(static_cast<unsigned char>(line[col]))) ++col;
    }
    return col;
}

void Editor::sync_blocks() const {
    if (parsed_ == buf.revision()) return;
    if (parsed_ + 1 == buf.revision() && blocks_.update_line(buf, buf.changed_line())) {
        parsed_ = buf.revision();
        return;
    }
    if (blocks_.line_count() != buf.line_count()) folded_.clear();
    blocks_.scan(buf);
    parsed_ = buf.revision();
    for (auto it = folded_.begin(); it != folded_.end();) {
        if (blocks_.end(*it) < 0) it = folded_.erase(it);
        else ++it;
    }
    rebuild_rows();
}

void Editor::rebuild_rows() const {
    rows_.clear();
    if (folded_.empty()) return;
    for (int i = 0; i < buf.line_count(); ++i) {
        rows_.push_back(i);
        if (folded_.count(i)) i = blocks_.end(i);
    }
}

int Editor::row_of(int line) const {
    if (rows_.empty()) return line;
    return static_cast<int>(std::upper_bound(rows_.begin(), rows_.end(), line) - rows_.begin()) - 1;
}

int Editor::row_count() const {
    return rows_.empty() ? buf.line_count() : static_cast<int>(rows_.size());
}

int Editor::line_at(int row) const {
    row = std::clamp(row, 0, row_count() - 1);
    return rows_.empty() ? row : rows_[row];
}

void Editor::set_fold(int line, bool collapse) {
    if (blocks_.end(line) < 0) return;
    if (collapse) {
        folded_.insert(line);
        const auto hidden = [&](int n) { return n > line && n <= blocks_.end(line); };
        if (hidden(buf.caret().line) || hidden(buf.anchor().line))
            buf.set_caret({line, static_cast<int>(buf.line(line).size())}, false);
    } else {
        folded_.erase(line);
    }
    rebuild_rows();
    hide_completions();
    clear_hover();
    wheel(0);
}

void Editor::fold(bool collapse) {
    sync_blocks();
    const int caret = buf.caret().line;
    for (int line = caret; line >= 0; --line) {
        if (blocks_.end(line) < caret || (folded_.count(line) != 0) == collapse) continue;
        set_fold(line, collapse);
        touch_caret();
        break;
    }
}

Pos Editor::pos_at(float x, float y) const {
    int line = static_cast<int>(std::floor((y - view_.y + scroll_px_) / line_h_));
    sync_blocks();
    line = line_at(line);
    return Pos{line, column_of(buf.line(line), x)};
}

void Editor::touch_caret() {
    blink_tick_ = SDL_GetTicks();
    ensure_caret_visible();
}

void Editor::ensure_caret_visible() {
    if (view_.h <= 0.0f) return;
    sync_blocks();
    const int caret = buf.caret().line;
    // Search, debugger navigation and go-to-definition can target a hidden line.
    while (line_at(row_of(caret)) != caret) {
        folded_.erase(line_at(row_of(caret)));
        rebuild_rows();
    }
    const float top = row_of(caret) * line_h_;
    const float bottom = top + line_h_;
    if (top < scroll_px_) scroll_px_ = top;
    if (bottom > scroll_px_ + view_.h) scroll_px_ = bottom - view_.h;
    const float max_scroll = std::max(0.0f, row_count() * line_h_ - view_.h + line_h_);
    scroll_px_ = std::clamp(scroll_px_, 0.0f, max_scroll);
}

static bool is_word(unsigned char c) {
    return std::isalnum(c) || c == '_' || c > 127;
}

void Editor::select_word_at(Pos p) {
    p.line = std::clamp(p.line, 0, buf.line_count() - 1);
    const std::string& s = buf.line(p.line);
    int l = std::clamp(p.col, 0, static_cast<int>(s.size()));
    int r = l;
    while (l > 0 && is_word(static_cast<unsigned char>(s[l - 1]))) --l;
    while (r < static_cast<int>(s.size()) && is_word(static_cast<unsigned char>(s[r]))) ++r;
    if (l == r) { // pick punctuation run
        while (l > 0 && !std::isspace(static_cast<unsigned char>(s[l - 1])) && !is_word(static_cast<unsigned char>(s[l - 1]))) --l;
        while (r < static_cast<int>(s.size()) && !std::isspace(static_cast<unsigned char>(s[r])) && !is_word(static_cast<unsigned char>(s[r]))) ++r;
    }
    buf.set_caret(Pos{p.line, l}, false);
    buf.set_caret(Pos{p.line, r}, true);
}

void Editor::select_line_at(int line) {
    line = std::clamp(line, 0, buf.line_count() - 1);
    buf.set_caret(Pos{line, 0}, false);
    if (line + 1 < buf.line_count()) buf.set_caret(Pos{line + 1, 0}, true);
    else buf.set_caret(Pos{line, static_cast<int>(buf.line(line).size())}, true);
}

void Editor::press(float x, float y, bool extend) {
    const std::uint32_t now = SDL_GetTicks();
    const float dx = x - last_click_x_;
    const float dy = y - last_click_y_;
    if (now - last_click_ms_ < 400 && (dx * dx + dy * dy) < 16.0f) click_count_++;
    else click_count_ = 1;
    last_click_ms_ = now;
    last_click_x_ = x;
    last_click_y_ = y;

    hide_completions();
    clear_hover();
    const Pos p = pos_at(x, y);
    const float gutter_edge = view_.x + gutter_w_;
    if (x >= gutter_edge - kFoldW && x < gutter_edge && blocks_.end(p.line) >= 0) {
        set_fold(p.line, !folded_.count(p.line));
        dragging_ = false;
        click_count_ = 0;
        return;
    }
    if (!extend && click_count_ == 2) {
        select_word_at(p);
        dragging_ = false;
        touch_caret();
        return;
    }
    if (!extend && click_count_ >= 3) {
        select_line_at(p.line);
        dragging_ = false;
        touch_caret();
        return;
    }
    buf.set_caret(p, extend);
    dragging_ = true;
    touch_caret();
}

void Editor::drag(float x, float y) {
    if (!dragging_) return;
    buf.set_caret(pos_at(x, y), true);
    touch_caret();
}

void Editor::wheel(float lines) {
    const float max_scroll = std::max(0.0f, row_count() * line_h_ - view_.h + line_h_);
    scroll_px_ = std::clamp(scroll_px_ - lines * line_h_, 0.0f, max_scroll);
}

static constexpr float kScrollW = 10.0f;

bool Editor::scrollbar_hit(float x, float y) const {
    return scrollbar_track_.w > 0.0f && ui::contains(scrollbar_track_, x, y);
}

void Editor::scrollbar_press(float y) {
    const float max_scroll = std::max(0.0f, row_count() * line_h_ - view_.h + line_h_);
    if (max_scroll <= 0.0f) return;
    if (ui::contains(scrollbar_thumb_, /*x*/ scrollbar_thumb_.x + 1.0f, y)) {
        scrollbar_dragging_ = true;
        scrollbar_drag_offset_ = y - scrollbar_thumb_.y;
        return;
    }
    // click on track: jump
    const float track_h = std::max(1.0f, scrollbar_track_.h - scrollbar_thumb_.h);
    const float rel = std::clamp((y - scrollbar_track_.y - scrollbar_thumb_.h * 0.5f) / track_h, 0.0f, 1.0f);
    scroll_px_ = rel * max_scroll;
    scrollbar_dragging_ = true;
    scrollbar_drag_offset_ = scrollbar_thumb_.h * 0.5f;
}

void Editor::scrollbar_drag(float y) {
    if (!scrollbar_dragging_) return;
    const float max_scroll = std::max(0.0f, row_count() * line_h_ - view_.h + line_h_);
    if (max_scroll <= 0.0f) return;
    const float track_h = std::max(1.0f, scrollbar_track_.h - scrollbar_thumb_.h);
    const float rel = std::clamp((y - scrollbar_track_.y - scrollbar_drag_offset_) / track_h, 0.0f, 1.0f);
    scroll_px_ = rel * max_scroll;
}

void Editor::show_completions(std::vector<CompletionItem> items) {
    completions_ = std::move(items);
    completion_index_ = 0;
    completion_first_ = 0;
    completion_open_ = !completions_.empty();
}

void Editor::hide_completions() {
    completion_open_ = false;
    completions_.clear();
}

void Editor::accept_completion() {
    if (!completion_open_ || completions_.empty()) return;
    const int index = std::clamp(completion_index_, 0, static_cast<int>(completions_.size()) - 1);
    const auto item = std::move(completions_[index]);
    hide_completions();
    if (item.start.line >= 0 && item.end.line >= 0) {
        buf.replace(item.start, item.end, item.insert);
    } else if (!item.insert.empty()) {
        auto [start, end] = buf.selection();
        if (start == end) {
            const auto& line = buf.line(start.line);
            while (start.col > 0 && is_word(static_cast<unsigned char>(line[start.col - 1]))) --start.col;
        }
        buf.replace(start, end, item.insert);
    }
    touch_caret();
}

bool Editor::key(SDL_Keycode k, SDL_Keymod mod) {
    const bool shift = (mod & SDL_KMOD_SHIFT) != 0;
    const bool ctrl = (mod & SDL_KMOD_CTRL) != 0;
    const bool alt = (mod & SDL_KMOD_ALT) != 0;
    if (completion_open_) {
        // The completion list owns the navigation keys while it is shown.
        if (k == SDLK_ESCAPE) { hide_completions(); return true; }
        if (k == SDLK_DOWN) {
            completion_index_ = std::min(completion_index_ + 1, static_cast<int>(completions_.size()) - 1);
            return true;
        }
        if (k == SDLK_UP) {
            completion_index_ = std::max(completion_index_ - 1, 0);
            return true;
        }
        if (k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_TAB) {
            accept_completion();
            return true;
        }
    }
    hide_completions();
    clear_hover();
    if (ctrl && shift && (k == SDLK_LEFTBRACKET || k == SDLK_RIGHTBRACKET ||
                          k == SDLK_LEFTBRACE || k == SDLK_RIGHTBRACE)) {
        fold(k == SDLK_LEFTBRACKET || k == SDLK_LEFTBRACE);
        return true;
    }
    const int pl = page_lines();
    if (!alt && !folded_.empty() && (k == SDLK_UP || k == SDLK_DOWN || k == SDLK_PAGEUP || k == SDLK_PAGEDOWN)) {
        sync_blocks();
        const int offset = k == SDLK_UP ? -1 : k == SDLK_DOWN ? 1 : k == SDLK_PAGEUP ? -pl : pl;
        const Pos p = buf.caret();
        buf.set_caret({line_at(row_of(p.line) + offset), p.col}, shift);
        touch_caret();
        return true;
    }
    switch (k) {
        case SDLK_LEFT:
            buf.move(ctrl ? Buffer::Move::WordLeft : Buffer::Move::Left, shift, pl);
            break;
        case SDLK_RIGHT:
            buf.move(ctrl ? Buffer::Move::WordRight : Buffer::Move::Right, shift, pl);
            break;
        case SDLK_UP:
            if (alt) { buf.move_lines(-1); break; }
            buf.move(Buffer::Move::Up, shift, pl);
            break;
        case SDLK_DOWN:
            if (alt) { buf.move_lines(1); break; }
            buf.move(Buffer::Move::Down, shift, pl);
            break;
        case SDLK_PAGEUP: buf.move(Buffer::Move::PageUp, shift, pl); break;
        case SDLK_PAGEDOWN: buf.move(Buffer::Move::PageDown, shift, pl); break;
        case SDLK_HOME:
            buf.move(ctrl ? Buffer::Move::DocStart : Buffer::Move::LineStart, shift, pl);
            break;
        case SDLK_END:
            buf.move(ctrl ? Buffer::Move::DocEnd : Buffer::Move::LineEnd, shift, pl);
            break;
        case SDLK_BACKSPACE:
            if (ctrl) buf.delete_word_back();
            else buf.backspace();
            break;
        case SDLK_DELETE:
            if (ctrl) buf.delete_word_forward();
            else buf.delete_forward();
            break;
        case SDLK_RETURN: buf.newline(); break;
        case SDLK_TAB: buf.indent(shift); break;
        case SDLK_A:
            if (!ctrl) return false;
            buf.select_all();
            break;
        case SDLK_C:
            if (!ctrl) return false;
            if (buf.has_selection()) SDL_SetClipboardText(buf.selected_text().c_str());
            return true;
        case SDLK_X:
            if (!ctrl) return false;
            if (buf.has_selection() && SDL_SetClipboardText(buf.selected_text().c_str())) buf.backspace();
            break;
        case SDLK_V: {
            if (!ctrl) return false;
            char* clip = SDL_GetClipboardText();
            if (clip) {
                const auto [start, end] = buf.selection();
                if (*clip) buf.replace(start, end, clip);
                SDL_free(clip);
            }
            break;
        }
        case SDLK_Z:
            if (!ctrl) return false;
            if (shift) buf.redo(); else buf.undo();
            break;
        case SDLK_Y:
            if (!ctrl) return false;
            buf.redo();
            break;
        case SDLK_D:
            if (!ctrl) return false;
            buf.duplicate_line_or_selection();
            break;
        case SDLK_SLASH:
            if (!ctrl) return false;
            buf.toggle_line_comment();
            break;
        case SDLK_K:
            if (!ctrl || !shift) return false;
            buf.delete_line();
            break;
        case SDLK_L:
            if (!ctrl) return false;
            select_line_at(buf.caret().line);
            break;
        default:
            return false;
    }
    touch_caret();
    return true;
}

void Editor::text(const char* utf8) {
    if (!utf8 || !*utf8) return;
    clear_hover();
    if (completion_open_) hide_completions();
    std::string in = utf8;
    // Auto-pairs for single-char input
    if (in.size() == 1) {
        const char c = in[0];
        const std::string& line = buf.line(buf.caret().line);
        const int col = buf.caret().col;
        const char next = (col < static_cast<int>(line.size())) ? line[col] : '\0';

        // skip-over closing
        if (!buf.has_selection() && (c == ')' || c == ']' || c == '}' || c == '"' || c == '\'')) {
            if (next == c) { buf.set_caret(Pos{buf.caret().line, col + 1}, false); touch_caret(); return; }
        }

        // electric '}': outdent when line is only indentation
        if (c == '}' && !buf.has_selection()) {
            bool only_ws = true;
            for (int i = 0; i < col; ++i) { if (line[i] != ' ' && line[i] != '\t') { only_ws = false; break; } }
            if (only_ws && col > 0) {
                int remove = 0;
                while (remove < 4 && remove < col && line[remove] == ' ') ++remove;
                if (remove == 0 && line[0] == '\t') remove = 1;
                if (remove > 0) {
                    const int cur_line = buf.caret().line;
                    buf.replace({cur_line, col - remove}, {cur_line, col}, "}");
                    touch_caret();
                    return;
                }
            }
        }

        auto wrap = [&](const std::string& open, const std::string& close) {
            if (buf.has_selection()) {
                const std::string sel = buf.selected_text();
                const auto [start,end] = buf.selection();
                buf.replace(start, end, open + sel + close);
                return true;
            }
            buf.replace(buf.caret(), buf.caret(), open + close);
            buf.set_caret(Pos{buf.caret().line, buf.caret().col - static_cast<int>(close.size())}, false);
            return true;
        };

        if (c == '(') { wrap("(", ")"); touch_caret(); return; }
        if (c == '[') { wrap("[", "]"); touch_caret(); return; }
        if (c == '{') { wrap("{", "}"); touch_caret(); return; }
        if (c == '"') {
            // don't wrap in weird middle-of-word cases when no selection
            if (buf.has_selection() || !is_word(static_cast<unsigned char>(next))) { wrap("\"", "\""); touch_caret(); return; }
        }
        if (c == '\'') {
            if (buf.has_selection()) { wrap("'", "'"); touch_caret(); return; }
            // avoid fighting C char literals too much: only auto-pair when not after word char
            const char prev = (col > 0) ? line[col - 1] : '\0';
            if (!is_word(static_cast<unsigned char>(prev)) && !is_word(static_cast<unsigned char>(next))) {
                wrap("'", "'"); touch_caret(); return;
            }
        }
    }

    buf.insert(in);
    touch_caret();
}

void Editor::draw(ui::Context& ctx) {
    SDL_Renderer* r = ctx.renderer;
    const ui::Palette& pal = ctx.palette;
    const bool light = ui::is_light_palette(pal);
    if (!font_) return;

    sync_blocks();
    wheel(0);
    const int n = buf.line_count();
    const int digits = static_cast<int>(std::to_string(n).size());
    gutter_w_ = digits * advance_ + 2 * kPad + kMarkW + kFoldW;

    ui::fill_rect(ctx, view_, pal.window_bg);
    ui::fill_rect(ctx, ui::Rect{view_.x, view_.y, gutter_w_, view_.h}, pal.panel_bg);

    SDL_Rect clip{static_cast<int>(view_.x), static_cast<int>(view_.y),
                  static_cast<int>(view_.w), static_cast<int>(view_.h)};
    SDL_SetRenderClipRect(r, &clip);

    const Pos caret = buf.caret();
    const auto [sel_a, sel_b] = buf.selection();
    const float tx = text_x();
    const int first = std::max(0, static_cast<int>(scroll_px_ / line_h_));
    const int last = std::min(row_count() - 1, first + static_cast<int>(view_.h / line_h_) + 1);

    std::string needle;
    if (buf.has_selection()) {
        const auto [sa,sb] = buf.selection();
        if (sa.line == sb.line) {
            needle = buf.line(sa.line).substr(sa.col, sb.col - sa.col);
            if (needle.size() > 80) needle.clear();
        }
    }

    for (int row = first; row <= last; ++row) {
        const int i = line_at(row);
        const float y = view_.y + row * line_h_ - scroll_px_;
        const std::string& s = buf.line(i);

        if (i == caret.line && !buf.has_selection()) {
            ui::fill_rect(ctx, ui::Rect{view_.x + gutter_w_, y, view_.w - gutter_w_, line_h_}, pal.panel_bg);
        }
        const bool stop_here = i + 1 == debug_line_;
        if (stop_here) {
            ui::fill_rect(ctx, ui::Rect{view_.x + gutter_w_, y, view_.w - gutter_w_, line_h_}, with_alpha(pal.accent, 60));
        }

        if (!needle.empty()) {
            std::size_t pos = 0;
            while ((pos = s.find(needle, pos)) != std::string::npos) {
                const int c0 = static_cast<int>(pos);
                const int c1 = c0 + static_cast<int>(needle.size());
                // don't overdraw actual selection (it has its own color)
                const float x0 = tx + advance_ * visual_col(s, c0);
                const float x1 = tx + advance_ * visual_col(s, c1);
                ui::fill_rect(ctx, ui::Rect{x0, y, x1 - x0, line_h_}, with_alpha(pal.accent, 30));
                pos += needle.size();
            }
        }

        if (buf.has_selection() && i >= sel_a.line && i <= sel_b.line) {
            const int c0 = i == sel_a.line ? sel_a.col : 0;
            const int c1 = i == sel_b.line ? sel_b.col : static_cast<int>(s.size());
            const float x0 = tx + advance_ * visual_col(s, c0);
            float x1 = tx + advance_ * visual_col(s, c1);
            if (i != sel_b.line) x1 += advance_;
            ui::fill_rect(ctx, ui::Rect{x0, y, x1 - x0, line_h_}, with_alpha(pal.accent, 70));
        }

        auto piece = [&](int from, int to, SDL_Color color) {
            const int v = visual_col(s, from);
            ui::draw_text(ctx, font_, expand_tabs(s.substr(from, to - from), v),
                          tx + advance_ * v, y, color);
        };
        const std::vector<Span> spans = highlight_line(s, blocks_.in_comment(i));
        int cursor = 0;
        for (const Span& sp : spans) {
            if (sp.begin > cursor) piece(cursor, sp.begin, pal.text);
            piece(sp.begin, sp.end, syntax_color(sp.kind, light, pal));
            cursor = sp.end;
        }
        if (cursor < static_cast<int>(s.size())) piece(cursor, static_cast<int>(s.size()), pal.text);

        // diagnostics underline
        const bool is_err = std::find(diag_errors_.begin(), diag_errors_.end(), i + 1) != diag_errors_.end();
        const bool is_warn = !is_err && std::find(diag_warnings_.begin(), diag_warnings_.end(), i + 1) != diag_warnings_.end();
        if (is_err || is_warn) {
            SDL_Color dc = is_err ? SDL_Color{220, 70, 70, 255} : SDL_Color{220, 180, 60, 255};
            const float uy = y + line_h_ - 2.0f;
            const float x0 = tx;
            const float x1 = tx + std::max(40.0f, advance_ * static_cast<float>(visual_col(s, static_cast<int>(s.size()))));
            for (float xx = x0; xx < x1; xx += 4.0f) {
                SDL_SetRenderDrawColor(ctx.renderer, dc.r, dc.g, dc.b, 220);
                SDL_RenderLine(ctx.renderer, xx, uy, xx + 2.0f, uy);
            }
        }

        if (blocks_.end(i) >= 0) {
            const float x = view_.x + gutter_w_ - kFoldW + 1;
            const float center = y + std::floor(line_h_ / 2);
            const bool closed = folded_.count(i);
            const auto color = closed ? pal.accent : pal.text_dim;
            ui::stroke_rect(ctx, {x, center - 5, 11, 11}, color);
            ui::fill_rect(ctx, {x + 3, center, 5, 1}, color);
            if (closed) {
                ui::fill_rect(ctx, {x + 5, center - 2, 1, 5}, color);
                const float end = tx + advance_ * visual_col(s, static_cast<int>(s.size()));
                ui::draw_text(ctx, font_, " … }", end, y, pal.accent);
            }
        }
        const std::string num = std::to_string(i + 1);
        ui::draw_text(ctx, font_, num,
                      view_.x + gutter_w_ - kFoldW - kPad - advance_ * static_cast<float>(num.size()),
                      y, stop_here ? pal.accent : (is_err ? SDL_Color{220,70,70,255} : (is_warn ? SDL_Color{220,180,60,255} : pal.text_dim)));
        for (const BreakMark& m : debug_marks_) {
            if (m.line != i + 1) continue;
            const SDL_Color dot = m.enabled ? SDL_Color{220, 50, 50, 255} : SDL_Color{130, 130, 130, 255};
            ui::fill_rounded_rect(ctx, ui::Rect{view_.x + 3.0f, y + (line_h_ - 10.0f) / 2.0f, 10.0f, 10.0f}, 5.0f, dot);
        }
    }

    // bracket match highlight
    auto draw_bracket = [&](Pos p) {
        const int row = row_of(p.line);
        if (row < first || row > last || line_at(row) != p.line) return;
        const std::string& ls = buf.line(p.line);
        if (p.col < 0 || p.col >= static_cast<int>(ls.size())) return;
        const float bx = tx + advance_ * visual_col(ls, p.col);
        const float by = view_.y + row * line_h_ - scroll_px_;
        ui::fill_rect(ctx, ui::Rect{bx, by, advance_, line_h_}, with_alpha(pal.accent, 45));
        // border
        SDL_FRect r{bx, by, advance_, line_h_};
        SDL_SetRenderDrawColor(ctx.renderer, pal.accent.r, pal.accent.g, pal.accent.b, 160);
        SDL_RenderRect(ctx.renderer, &r);
    };
    Pos bracket = caret;
    Pos partner = blocks_.partner(bracket);
    if (partner.line < 0 && bracket.col > 0) {
        --bracket.col;
        partner = blocks_.partner(bracket);
    }
    if (partner.line >= 0) {
        draw_bracket(bracket);
        draw_bracket(partner);
    }

    const bool blink_on = ((SDL_GetTicks() - blink_tick_) / 500) % 2 == 0;
    if (blink_on && row_of(caret.line) >= first && row_of(caret.line) <= last) {
        const std::string& s = buf.line(caret.line);
        const float cx = tx + advance_ * visual_col(s, caret.col);
        const float cy = view_.y + row_of(caret.line) * line_h_ - scroll_px_;
        ui::fill_rect(ctx, ui::Rect{cx, cy, 2.0f, line_h_}, pal.text);
    }

    // scrollbar
    {
        const float content_h = static_cast<float>(row_count()) * line_h_;
        scrollbar_track_ = ui::Rect{view_.x + view_.w - kScrollW, view_.y, kScrollW, view_.h};
        ui::fill_rect(ctx, scrollbar_track_, pal.panel_bg);
        if (content_h > view_.h && view_.h > 0.0f) {
            const float thumb_h = std::max(24.0f, view_.h * (view_.h / content_h));
            const float max_scroll = std::max(0.0f, content_h - view_.h + line_h_);
            const float t = (max_scroll > 0.0f) ? (scroll_px_ / max_scroll) : 0.0f;
            const float thumb_y = scrollbar_track_.y + t * (scrollbar_track_.h - thumb_h);
            scrollbar_thumb_ = ui::Rect{scrollbar_track_.x + 1.0f, thumb_y, kScrollW - 2.0f, thumb_h};
            ui::fill_rect(ctx, scrollbar_thumb_, pal.button_active);
        } else {
            scrollbar_thumb_ = {};
        }
    }

    SDL_SetRenderClipRect(r, nullptr);
    draw_lsp_popups(ctx);
}

void Editor::draw_lsp_popups(ui::Context& ctx) {
    if (!font_ || view_.w <= 0.0f) return;
    const ui::Palette& pal = ctx.palette;
    const Pos caret = buf.caret();
    const std::string& line = buf.line(caret.line);
    const float caret_x = text_x() + advance_ * static_cast<float>(visual_col(line, caret.col));
    const float caret_y = view_.y + row_of(caret.line) * line_h_ - scroll_px_;

    if (!hover_text_.empty()) {
        std::vector<std::string> lines;
        std::string current;
        for (const char c : hover_text_) {
            if (c == '\n') {
                lines.push_back(current);
                current.clear();
            } else {
                current += c;
            }
        }
        lines.push_back(current);
        if (lines.size() > 8) {
            lines.resize(8);
            lines.back() += " ...";
        }
        float w = 0.0f;
        for (const std::string& l : lines) w = std::max(w, ui::text_width(font_, l));
        w = std::min(w + 16.0f, std::max(80.0f, view_.w - 16.0f));
        const float h = static_cast<float>(lines.size()) * line_h_ + 10.0f;
        float x = std::clamp(caret_x, view_.x + 4.0f, view_.x + view_.w - w - 4.0f);
        float y = caret_y - h - 4.0f;
        if (y < view_.y + 4.0f) y = caret_y + line_h_ + 4.0f;
        const ui::Rect box{x, y, w, h};
        ui::fill_rect(ctx, box, pal.popup_bg);
        ui::stroke_rect(ctx, box, pal.popup_border);
        float ty = y + 5.0f;
        for (const std::string& l : lines) {
            ui::draw_text(ctx, font_, l, x + 8.0f, ty, pal.text);
            ty += line_h_;
        }
    }

    if (!completion_open_ || completions_.empty()) return;
    constexpr int kMaxRows = 10;
    const int rows = std::min(kMaxRows, static_cast<int>(completions_.size()));
    if (completion_index_ < completion_first_) completion_first_ = completion_index_;
    if (completion_index_ >= completion_first_ + rows) completion_first_ = completion_index_ - rows + 1;
    float w = 160.0f;
    for (int i = completion_first_; i < completion_first_ + rows; ++i) {
        const CompletionItem& item = completions_[static_cast<std::size_t>(i)];
        w = std::max(w, ui::text_width(font_, item.label) + ui::text_width(font_, item.detail) + 32.0f);
    }
    w = std::min(w, std::max(120.0f, view_.w - 16.0f));
    const float row_h = line_h_ + 2.0f;
    const float h = static_cast<float>(rows) * row_h + 4.0f;
    float x = std::clamp(caret_x, view_.x + 4.0f, view_.x + view_.w - w - 4.0f);
    float y = caret_y + line_h_ + 2.0f;
    if (y + h > view_.y + view_.h) y = std::max(view_.y + 2.0f, caret_y - h - 2.0f);
    const ui::Rect box{x, y, w, h};
    ui::fill_rect(ctx, box, pal.popup_bg);
    ui::stroke_rect(ctx, box, pal.popup_border);
    for (int i = 0; i < rows; ++i) {
        const int index = completion_first_ + i;
        const CompletionItem& item = completions_[static_cast<std::size_t>(index)];
        const ui::Rect row{x + 1.0f, y + 2.0f + static_cast<float>(i) * row_h, w - 2.0f, row_h};
        if (index == completion_index_) ui::fill_rect(ctx, row, pal.button_active);
        ui::draw_text(ctx, font_, item.label, row.x + 6.0f, row.y + 1.0f, pal.text);
        if (!item.detail.empty()) {
            const float dx = row.x + w - 10.0f - ui::text_width(font_, item.detail);
            if (dx > row.x + 8.0f + ui::text_width(font_, item.label)) {
                ui::draw_text(ctx, font_, item.detail, dx, row.y + 1.0f, pal.text_dim);
            }
        }
    }
}

} // namespace code
