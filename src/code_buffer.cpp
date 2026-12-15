#include "code_buffer.hpp"

#include <algorithm>
#include <cctype>
#include <iterator>

namespace code {

namespace {

constexpr std::size_t kUndoLimit = 300;

bool is_cont(unsigned char c) { return (c & 0xC0) == 0x80; }

int prev_char(const std::string& s, int pos) {
    if (pos <= 0) return 0;
    --pos;
    while (pos > 0 && is_cont(s[pos])) --pos;
    return pos;
}

int next_char(const std::string& s, int pos) {
    ++pos;
    while (pos < static_cast<int>(s.size()) && is_cont(s[pos])) ++pos;
    return pos;
}

std::string leading_ws(const std::string& s) {
    std::size_t n = 0;
    while (n < s.size() && (s[n] == ' ' || s[n] == '\t')) ++n;
    return s.substr(0, n);
}

bool is_word_char(unsigned char c) {
    return std::isalnum(c) || c == '_' || c > 127;
}

int word_left(const std::string& s, int pos) {
    int i = std::max(0, pos);
    while (i > 0 && std::isspace(static_cast<unsigned char>(s[i - 1]))) --i;
    if (i > 0 && is_word_char(static_cast<unsigned char>(s[i - 1]))) {
        while (i > 0 && is_word_char(static_cast<unsigned char>(s[i - 1]))) --i;
    } else if (i > 0) {
        while (i > 0 && !std::isspace(static_cast<unsigned char>(s[i - 1])) &&
               !is_word_char(static_cast<unsigned char>(s[i - 1]))) --i;
    }
    while (i > 0 && is_cont(static_cast<unsigned char>(s[i]))) --i;
    return i;
}

int word_right(const std::string& s, int pos) {
    int i = std::clamp(pos, 0, static_cast<int>(s.size()));
    const int n = static_cast<int>(s.size());
    if (i < n && is_word_char(static_cast<unsigned char>(s[i]))) {
        while (i < n && is_word_char(static_cast<unsigned char>(s[i]))) ++i;
    } else if (i < n && !std::isspace(static_cast<unsigned char>(s[i]))) {
        while (i < n && !std::isspace(static_cast<unsigned char>(s[i])) &&
               !is_word_char(static_cast<unsigned char>(s[i]))) ++i;
    }
    while (i < n && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    return i;
}

} // namespace

Buffer::Buffer() : lines_{std::string()} {}

void Buffer::load(const std::string& text) {
    lines_.clear();
    endings_.clear();
    preferred_ = Eol::LF;
    bom_ = text.compare(0, 3, "\xEF\xBB\xBF") == 0;
    std::size_t start = bom_ ? 3 : 0;
    for (std::size_t i = start; i < text.size(); ++i) {
        if (text[i] != '\r' && text[i] != '\n') continue;
        lines_.push_back(text.substr(start, i - start));
        Eol ending = text[i] == '\r' ? Eol::CR : Eol::LF;
        if (ending == Eol::CR && i + 1 < text.size() && text[i + 1] == '\n') {
            ending = Eol::CRLF;
            ++i;
        }
        if (endings_.empty()) preferred_ = ending;
        endings_.push_back(ending);
        start = i + 1;
    }
    lines_.push_back(text.substr(start));
    endings_.push_back(preferred_); // sentinel for the last line
    caret_ = anchor_ = Pos{};
    undo_ = {};
    redo_ = {};
    changed_line_ = -1;
    state_ = ++revision_;
    mark_saved();
}

std::string Buffer::file_text() const {
    std::string out = bom_ ? "\xEF\xBB\xBF" : "";
    for (std::size_t i = 0; i < lines_.size(); ++i) {
        out += lines_[i];
        if (i + 1 < lines_.size()) {
            if (endings_[i] != Eol::LF) out += '\r';
            if (endings_[i] != Eol::CR) out += '\n';
        }
    }
    return out;
}

std::string Buffer::text() const {
    std::string out;
    for (std::size_t i = 0; i < lines_.size(); ++i) {
        if (i) out += '\n';
        out += lines_[i];
    }
    return out;
}

std::pair<Pos, Pos> Buffer::selection() const {
    return caret_ < anchor_ ? std::make_pair(caret_, anchor_) : std::make_pair(anchor_, caret_);
}

std::string Buffer::selected_text() const {
    if (!has_selection()) return std::string();
    const auto [a, b] = selection();
    if (a.line == b.line) return lines_[a.line].substr(a.col, b.col - a.col);
    std::string out = lines_[a.line].substr(a.col);
    for (int i = a.line + 1; i < b.line; ++i) out += '\n' + lines_[i];
    out += '\n' + lines_[b.line].substr(0, b.col);
    return out;
}

Pos Buffer::clamp(Pos p) const {
    p.line = std::clamp(p.line, 0, line_count() - 1);
    const std::string& s = lines_[p.line];
    p.col = std::clamp(p.col, 0, static_cast<int>(s.size()));
    while (p.col > 0 && p.col < static_cast<int>(s.size()) && is_cont(s[p.col])) --p.col;
    return p;
}

void Buffer::set_caret(Pos p, bool extend) {
    caret_ = clamp(p);
    if (!extend) anchor_ = caret_;
    last_kind_ = Kind::Other;
}

void Buffer::select_all() {
    anchor_ = Pos{0, 0};
    caret_ = Pos{line_count() - 1, static_cast<int>(lines_.back().size())};
    last_kind_ = Kind::Other;
}

void Buffer::move(Move m, bool extend, int page_lines) {
    Pos p = caret_;
    if (!extend && has_selection() && (m == Move::Left || m == Move::Right)) {
        p = m == Move::Left ? selection().first : selection().second;
        set_caret(p, false);
        return;
    }
    switch (m) {
        case Move::Left:
            if (p.col > 0) {
                p.col = prev_char(lines_[p.line], p.col);
            } else if (p.line > 0) {
                p = Pos{p.line - 1, static_cast<int>(lines_[p.line - 1].size())};
            }
            break;
        case Move::Right:
            if (p.col < static_cast<int>(lines_[p.line].size())) {
                p.col = next_char(lines_[p.line], p.col);
            } else if (p.line + 1 < line_count()) {
                p = Pos{p.line + 1, 0};
            }
            break;
        case Move::Up: p.line = std::max(0, p.line - 1); break;
        case Move::Down: p.line = std::min(line_count() - 1, p.line + 1); break;
        case Move::PageUp: p.line = std::max(0, p.line - page_lines); break;
        case Move::PageDown: p.line = std::min(line_count() - 1, p.line + page_lines); break;
        case Move::LineStart: p.col = 0; break;
        case Move::LineEnd: p.col = static_cast<int>(lines_[p.line].size()); break;
        case Move::DocStart: p = Pos{0, 0}; break;
        case Move::DocEnd: p = Pos{line_count() - 1, static_cast<int>(lines_.back().size())}; break;
        case Move::WordLeft:
            if (p.col > 0) {
                p.col = word_left(lines_[p.line], p.col);
            } else if (p.line > 0) {
                p = Pos{p.line - 1, static_cast<int>(lines_[p.line - 1].size())};
            }
            break;
        case Move::WordRight:
            if (p.col < static_cast<int>(lines_[p.line].size())) {
                p.col = word_right(lines_[p.line], p.col);
            } else if (p.line + 1 < line_count()) {
                p = Pos{p.line + 1, 0};
            }
            break;
    }
    set_caret(p, extend);
}

void Buffer::History::push(Change change) {
    constexpr std::size_t budget = 16 * 1024 * 1024;
    bytes += change.bytes;
    entries.push_back(std::move(change));
    while (entries.size() > kUndoLimit || (bytes > budget && entries.size() > 1)) {
        bytes -= entries.front().bytes;
        entries.pop_front();
    }
}

Buffer::Change Buffer::capture(int first, int last) const {
    Change ch{first, line_count() - last - 1,
              {lines_.begin() + first, lines_.begin() + last + 1},
              {endings_.begin() + first, endings_.begin() + last + 1},
              caret_, anchor_, state_, 0};
    for (const auto& line : ch.lines) ch.bytes += sizeof(line) + line.size() + sizeof(Eol);
    return ch;
}

void Buffer::begin_edit(Kind kind) {
    const auto [a,b] = selection();
    begin_edit(kind, a.line, b.line);
}

void Buffer::begin_edit(Kind kind, int first, int last) {
    if (kind != Kind::Typing || last_kind_ != Kind::Typing || has_selection()) {
        undo_.push(capture(first, last));
        if (!redo_.entries.empty()) redo_ = {};
    }
    changed_line_ = first == last ? first : -1;
    last_kind_ = kind;
    state_ = ++revision_;
}

void Buffer::erase_range(Pos a, Pos b) {
    if (a.line == b.line) {
        lines_[a.line].erase(a.col, b.col - a.col);
        return;
    }
    lines_[a.line] = lines_[a.line].substr(0, a.col) + lines_[b.line].substr(b.col);
    lines_.erase(lines_.begin() + a.line + 1, lines_.begin() + b.line + 1);
    endings_.erase(endings_.begin() + a.line, endings_.begin() + b.line);
}

void Buffer::erase_selection() {
    const auto [a, b] = selection();
    erase_range(a, b);
    caret_ = anchor_ = a;
}

Pos Buffer::insert_at(Pos at, const std::string& s) {
    const auto first_break = s.find_first_of("\r\n");
    if (first_break == std::string::npos) {
        lines_[at.line].insert(at.col, s);
        return {at.line, at.col + static_cast<int>(s.size())};
    }
    std::vector<std::string> parts;
    std::size_t start = first_break;
    while (start != std::string::npos) {
        if (s[start] == '\r' && start + 1 < s.size() && s[start + 1] == '\n') ++start;
        ++start;
        const auto next = s.find_first_of("\r\n", start);
        parts.push_back(s.substr(start, next - start));
        start = next;
    }
    const Pos end{at.line + static_cast<int>(parts.size()), static_cast<int>(parts.back().size())};
    parts.back() += lines_[at.line].substr(at.col);
    lines_[at.line].replace(at.col, std::string::npos, s, 0, first_break);
    lines_.insert(lines_.begin() + at.line + 1,
                  std::make_move_iterator(parts.begin()), std::make_move_iterator(parts.end()));
    endings_.insert(endings_.begin() + at.line, parts.size(), preferred_);
    return end;
}

void Buffer::replace(Pos from, Pos to, const std::string& utf8) {
    from = clamp(from);
    to = clamp(to);
    if (to < from) std::swap(from, to);
    if (from == to && utf8.empty()) return;
    begin_edit(Kind::Other, from.line, to.line);
    erase_range(from, to);
    caret_ = anchor_ = insert_at(from, utf8);
}

void Buffer::replace_all(const std::string& utf8) {
    const auto old_caret = caret_, old_anchor = anchor_;
    const auto endings = endings_;
    replace({}, {line_count()-1, static_cast<int>(lines_.back().size())}, utf8);
    if (endings.size() == endings_.size()) endings_ = endings;
    caret_ = clamp(old_caret);
    anchor_ = clamp(old_anchor);
}

void Buffer::insert(const std::string& utf8) {
    if (utf8.empty()) return;
    begin_edit(Kind::Typing);
    if (has_selection()) erase_selection();
    const Pos end = insert_at(caret_, utf8);
    caret_ = anchor_ = end;
}

void Buffer::newline() {
    begin_edit(Kind::Other);
    if (has_selection()) erase_selection();
    const std::string& line = lines_[caret_.line];
    const std::string ws = leading_ws(line);
    const std::string indent = ws.substr(0, std::min<std::size_t>(ws.size(), static_cast<std::size_t>(caret_.col)));
    const char before = caret_.col > 0 ? line[static_cast<std::size_t>(caret_.col - 1)] : '\0';
    // skip spaces to see next char
    std::size_t next = static_cast<std::size_t>(caret_.col);
    while (next < line.size() && (line[next] == ' ' || line[next] == '\t')) ++next;
    const char after = next < line.size() ? line[next] : '\0';

    if (before == '{' && after == '}') {
        const std::string inner = indent + "    ";
        const Pos end = insert_at(caret_, "\n" + inner + "\n" + indent);
        caret_ = anchor_ = Pos{caret_.line + 1, static_cast<int>(inner.size())};
        (void)end;
        return;
    }
    std::string extra;
    if (before == '{' || before == '(' || before == '[') extra = "    ";
    const Pos end = insert_at(caret_, "\n" + indent + extra);
    caret_ = anchor_ = end;
}

void Buffer::backspace() {
    if (!has_selection() && caret_.col == 0 && caret_.line == 0) return;
    if (has_selection()) {
        begin_edit(Kind::Other);
        erase_selection();
        return;
    }
    Pos from = caret_;
    if (from.col > 0) {
        from.col = prev_char(lines_[from.line], from.col);
    } else {
        from = Pos{from.line - 1, static_cast<int>(lines_[from.line - 1].size())};
    }
    begin_edit(Kind::Other, from.line, caret_.line);
    erase_range(from, caret_);
    caret_ = anchor_ = from;
}

void Buffer::delete_forward() {
    if (!has_selection() && caret_.col == static_cast<int>(lines_[caret_.line].size())
        && caret_.line + 1 >= line_count()) {
        return;
    }
    if (has_selection()) {
        begin_edit(Kind::Other);
        erase_selection();
        return;
    }
    Pos to = caret_;
    if (to.col < static_cast<int>(lines_[to.line].size())) {
        to.col = next_char(lines_[to.line], to.col);
    } else {
        to = Pos{to.line + 1, 0};
    }
    begin_edit(Kind::Other, caret_.line, to.line);
    erase_range(caret_, to);
}

void Buffer::indent(bool outdent) {
    begin_edit(Kind::Other);
    const bool multi = has_selection() && selection().first.line != selection().second.line;
    if (!multi) {
        if (!outdent) {
            if (has_selection()) erase_selection();
            const Pos end = insert_at(caret_, "    ");
            caret_ = anchor_ = end;
            return;
        }
        std::string& ln = lines_[caret_.line];
        std::size_t n = 0;
        while (n < 4 && n < ln.size() && ln[n] == ' ') ++n;
        if (n == 0 && !ln.empty() && ln[0] == '\t') n = 1;
        ln.erase(0, n);
        caret_.col = std::max(0, caret_.col - static_cast<int>(n));
        anchor_ = caret_;
        return;
    }
    const auto [a, b] = selection();
    for (int i = a.line; i <= b.line; ++i) {
        std::string& ln = lines_[i];
        if (!outdent) {
            ln.insert(0, "    ");
        } else {
            std::size_t n = 0;
            while (n < 4 && n < ln.size() && ln[n] == ' ') ++n;
            if (n == 0 && !ln.empty() && ln[0] == '\t') n = 1;
            ln.erase(0, n);
        }
    }
    anchor_ = Pos{a.line, 0};
    caret_ = Pos{b.line, static_cast<int>(lines_[b.line].size())};
}

void Buffer::delete_word_back() {
    if (has_selection()) { backspace(); return; }
    Pos to = caret_;
    Pos from = to;
    if (from.col > 0) {
        from.col = word_left(lines_[from.line], from.col);
    } else if (from.line > 0) {
        from = Pos{from.line - 1, static_cast<int>(lines_[from.line - 1].size())};
    } else {
        return;
    }
    begin_edit(Kind::Other, from.line, to.line);
    erase_range(from, to);
    caret_ = anchor_ = from;
}

void Buffer::delete_word_forward() {
    if (has_selection()) { delete_forward(); return; }
    Pos from = caret_;
    Pos to = from;
    if (to.col < static_cast<int>(lines_[to.line].size())) {
        to.col = word_right(lines_[to.line], to.col);
    } else if (to.line + 1 < line_count()) {
        to = Pos{to.line + 1, 0};
    } else {
        return;
    }
    begin_edit(Kind::Other, from.line, to.line);
    erase_range(from, to);
    caret_ = anchor_ = from;
}

void Buffer::duplicate_line_or_selection() {
    begin_edit(Kind::Other);
    if (has_selection()) {
        const std::string sel = selected_text();
        const Pos at = selection().second;
        caret_ = anchor_ = at;
        const Pos end = insert_at(at, sel);
        caret_ = anchor_ = end;
        return;
    }
    const int l = caret_.line;
    const std::string copy = lines_[l];
    lines_.insert(lines_.begin() + l + 1, copy);
    endings_.insert(endings_.begin() + l, preferred_);
    caret_.line += 1;
    anchor_ = caret_;
}

void Buffer::delete_line() {
    begin_edit(Kind::Other);
    const int l = caret_.line;
    if (line_count() == 1) {
        lines_[0].clear();
        caret_ = anchor_ = Pos{0, 0};
        return;
    }
    lines_.erase(lines_.begin() + l);
    endings_.erase(endings_.begin() + l);
    const int nl = std::min(l, line_count() - 1);
    caret_ = anchor_ = clamp({nl, caret_.col});
}

void Buffer::move_lines(int delta) {
    if (delta == 0) return;
    const auto [a, b] = selection();
    const int start = a.line;
    const int end = b.line;
    if (delta < 0 && start == 0) return;
    if (delta > 0 && end >= line_count() - 1) return;
    begin_edit(Kind::Other, start - (delta < 0), end + (delta > 0));
    if (delta < 0) {
        std::string tmp = lines_[start - 1];
        for (int i = start - 1; i < end; ++i) lines_[i] = lines_[i + 1];
        lines_[end] = tmp;
        caret_.line -= 1;
        anchor_.line -= 1;
    } else {
        std::string tmp = lines_[end + 1];
        for (int i = end + 1; i > start; --i) lines_[i] = lines_[i - 1];
        lines_[start] = tmp;
        caret_.line += 1;
        anchor_.line += 1;
    }
}

void Buffer::toggle_line_comment() {
    begin_edit(Kind::Other);
    const auto [a, b] = selection();
    const int start = a.line;
    const int end = b.line;
    // determine if all non-empty lines are commented
    bool all_commented = true;
    for (int i = start; i <= end; ++i) {
        const std::string& ln = lines_[i];
        std::size_t p = 0;
        while (p < ln.size() && (ln[p] == ' ' || ln[p] == '\t')) ++p;
        if (p >= ln.size()) continue;
        if (!(p + 1 < ln.size() && ln[p] == '/' && ln[p + 1] == '/')) { all_commented = false; break; }
    }
    for (int i = start; i <= end; ++i) {
        std::string& ln = lines_[i];
        std::size_t p = 0;
        while (p < ln.size() && (ln[p] == ' ' || ln[p] == '\t')) ++p;
        if (p >= ln.size() && all_commented) continue;
        if (all_commented) {
            // remove // and one optional space
            if (p + 1 < ln.size() && ln[p] == '/' && ln[p + 1] == '/') {
                std::size_t erase_n = 2;
                if (p + 2 < ln.size() && ln[p + 2] == ' ') erase_n = 3;
                ln.erase(p, erase_n);
            }
        } else {
            if (p >= ln.size()) continue; // skip empty lines when commenting
            ln.insert(p, "// ");
        }
    }
    anchor_ = Pos{start, 0};
    caret_ = Pos{end, static_cast<int>(lines_[end].size())};
}

bool Buffer::restore(History& from, History& to) {
    if (from.entries.empty()) return false;
    auto& ch = from.entries.back();
    const int after = line_count() - ch.suffix;
    changed_line_ = after == ch.first + 1 && ch.lines.size() == 1 ? ch.first : -1;
    to.push(capture(ch.first, after - 1));
    auto restore_slice = [&](auto& data, auto& saved) {
        const int end = ch.first + static_cast<int>(saved.size());
        if (after > end) data.erase(data.begin() + end, data.begin() + after);
        if (after < end) data.insert(data.begin() + after, saved.begin() + (after - ch.first), saved.end());
        std::move(saved.begin(), saved.begin() + (std::min(after, end) - ch.first), data.begin() + ch.first);
    };
    restore_slice(lines_, ch.lines);
    restore_slice(endings_, ch.endings);
    caret_ = ch.caret;
    anchor_ = ch.anchor;
    state_ = ch.state;
    ++revision_;
    last_kind_ = Kind::Other;
    from.bytes -= ch.bytes;
    from.entries.pop_back();
    return true;
}

bool Buffer::undo() { return restore(undo_, redo_); }
bool Buffer::redo() { return restore(redo_, undo_); }

namespace {
template<typename Emit>
void scan_brackets(const std::string& s, bool& comment, char& quote, std::string& raw_end, Emit emit) {
    for (std::size_t col = 0; col < s.size(); ++col) {
        const char c = s[col];
        const char next = col + 1 < s.size() ? s[col + 1] : '\0';
        if (comment) {
            if (c == '*' && next == '/') { ++col; comment = false; }
            continue;
        }
        if (!raw_end.empty()) {
            const auto found = s.find(raw_end, col);
            if (found == std::string::npos) break;
            col = found + raw_end.size() - 1;
            raw_end.clear();
            continue;
        }
        if (quote) {
            if (c == '\\') ++col;
            else if (c == quote) quote = 0;
            continue;
        }
        if (c == '/' && next == '/') break;
        if (c == '/' && next == '*') { comment = true; ++col; continue; }
        if (c == 'R' && next == '"') {
            const auto open = s.find('(', col + 2);
            if (open != std::string::npos && open - col <= 18) {
                raw_end = ")" + s.substr(col + 2, open - col - 2) + "\"";
                col = open;
                continue;
            }
        }
        if (c == '\'' && col > 0 && std::isxdigit(static_cast<unsigned char>(s[col-1])) &&
            std::isxdigit(static_cast<unsigned char>(next))) continue; // C++ digit separator
        if (c == '"' || c == '\'') { quote = c; continue; }
        if (c == '(' || c == '[' || c == '{' || c == ')' || c == ']' || c == '}')
            emit(c, static_cast<int>(col));
    }
    if (s.empty() || s.back() != '\\') quote = 0;
}
} // namespace

void Blocks::scan(const Buffer& buf) {
    ends_.assign(buf.line_count(), -1);
    states_.resize(buf.line_count() + 1);
    brackets_.clear();
    std::vector<int> stack;
    bool comment = false;
    char quote = 0;
    std::string raw_end;
    states_[0] = State::Code;
    for (int line = 0; line < buf.line_count(); ++line) {
        scan_brackets(buf.line(line), comment, quote, raw_end, [&](char c, int col) {
            const int index = static_cast<int>(brackets_.size());
            brackets_.push_back({{line, col}, c});
            if (c == '(' || c == '[' || c == '{') {
                stack.push_back(index);
            } else if (!stack.empty()) {
                auto& open = brackets_[stack.back()];
                if ((c == ')' && open.symbol != '(') || (c == ']' && open.symbol != '[') ||
                    (c == '}' && open.symbol != '{')) return;
                open.partner = index;
                brackets_.back().partner = stack.back();
                stack.pop_back();
                if (c == '}' && open.pos.line != line) ends_[open.pos.line] = line;
            }
        });
        states_[line + 1] = comment ? State::Comment :
                              quote || !raw_end.empty() ? State::ContinuedString : State::Code;
    }
}

bool Blocks::update_line(const Buffer& buf, int line) {
    // When the sequence of delimiters and the outgoing lexical state are
    // unchanged, all pairing indices and all fold ranges are still valid.
    if (line < 0 || line >= line_count() || buf.line_count() != line_count() ||
        states_[line] == State::ContinuedString) return false;
    auto it = std::lower_bound(brackets_.begin(), brackets_.end(), line,
                               [](const Bracket& b, int n) { return b.pos.line < n; });
    bool comment = in_comment(line);
    char quote = 0;
    std::string raw_end;
    bool valid = true;
    scan_brackets(buf.line(line), comment, quote, raw_end, [&](char c, int col) {
        if (it == brackets_.end() || it->pos.line != line || it->symbol != c) {
            valid = false;
            return;
        }
        it->pos.col = col;
        ++it;
    });
    return valid && (it == brackets_.end() || it->pos.line != line) &&
           !quote && raw_end.empty() && states_[line + 1] == (comment ? State::Comment : State::Code);
}

Pos Blocks::partner(Pos at) const {
    const auto it = std::lower_bound(brackets_.begin(), brackets_.end(), at,
                                     [](const Bracket& b, Pos p) { return b.pos < p; });
    if (it == brackets_.end() || !(it->pos == at) || it->partner < 0) return {-1, -1};
    return brackets_[it->partner].pos;
}

} // namespace code
