#include "ldgen.hpp"

#include <cctype>
#include <fstream>

namespace ldgen {

bool EntryFlag::operator==(const EntryFlag& o) const {
    if (kind != o.kind) return false;
    switch (kind) {
        case Kind::Surround: return symbol == o.symbol && pre == o.pre && post == o.post;
        case Kind::Align: return alignment == o.alignment && pre == o.pre && post == o.post;
        case Kind::Keep: return true;
        case Kind::Sort: return first == o.first && second == o.second;
    }
    return false;
}

bool Flag::operator==(const Flag& o) const {
    return section == o.section && target == o.target && flags == o.flags;
}

namespace {

struct Line {
    int indent = 0;
    std::string text;  // without indentation, comments or trailing blanks
    int no = 0;
};

bool is_ident_start(char c) { return std::isalpha(static_cast<unsigned char>(c)) || c == '_'; }
bool is_ident_char(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

bool is_ident(const std::string& s) {
    if (s.empty() || !is_ident_start(s[0])) return false;
    for (char c : s) {
        if (!is_ident_char(c)) return false;
    }
    return true;
}

std::string trim(const std::string& s) {
    std::size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

// Cursor over the text of one entry, used for the parts with a grammar of their own (flags, entries).
struct Cursor {
    const std::string& s;
    std::size_t p = 0;

    void skip() {
        while (p < s.size() && std::isspace(static_cast<unsigned char>(s[p]))) ++p;
    }
    bool at_end() {
        skip();
        return p >= s.size();
    }
    bool eat(const std::string& lit) {
        skip();
        if (s.compare(p, lit.size(), lit) == 0) {
            p += lit.size();
            return true;
        }
        return false;
    }
    // A keyword only matches as a whole word.
    bool keyword(const std::string& kw) {
        skip();
        if (s.compare(p, kw.size(), kw) != 0) return false;
        const std::size_t e = p + kw.size();
        if (e < s.size() && is_ident_char(s[e])) return false;
        p = e;
        return true;
    }
    bool ident(std::string& out) {
        skip();
        if (p >= s.size() || !is_ident_start(s[p])) return false;
        std::size_t e = p;
        while (e < s.size() && is_ident_char(s[e])) ++e;
        out = s.substr(p, e - p);
        p = e;
        return true;
    }
    bool number(std::string& out) {
        skip();
        std::size_t e = p;
        while (e < s.size() && std::isdigit(static_cast<unsigned char>(s[e]))) ++e;
        if (e == p) return false;
        out = s.substr(p, e - p);
        p = e;
        return true;
    }
};

class FileParser {
public:
    FileParser(const std::string& path, const ConditionFn& condition) : path_(path), condition_(condition) {}

    bool load(std::string& error) {
        std::ifstream in(path_);
        if (!in) {
            error = "не открыт фрагмент: " + path_;
            return false;
        }
        std::string raw;
        int no = 0;
        while (std::getline(in, raw)) {
            ++no;
            const std::size_t hash = raw.find('#');
            if (hash != std::string::npos) raw = raw.substr(0, hash);
            if (!raw.empty() && raw.back() == '\r') raw.pop_back();
            const std::string text = trim(raw);
            if (text.empty()) continue;
            int indent = 0;
            while (indent < static_cast<int>(raw.size()) && std::isspace(static_cast<unsigned char>(raw[indent]))) ++indent;
            lines_.push_back(Line{indent, text, no});
        }
        return true;
    }

    bool parse(std::vector<Fragment>& out, std::string& error) {
        pos_ = 0;
        std::vector<Fragment> items;
        if (!parse_top(items, error)) return false;
        out = std::move(items);
        return true;
    }

private:
    std::string path_;
    const ConditionFn& condition_;
    std::vector<Line> lines_;
    std::size_t pos_ = 0;

    std::string where(const Line& l) const { return path_ + ":" + std::to_string(l.no); }

    bool fail(const Line& l, const std::string& msg, std::string& error) const {
        error = where(l) + ": " + msg;
        return false;
    }

    // Lines below `indent` belong to the block that starts after a header at `indent`.
    bool in_block(int indent) const { return pos_ < lines_.size() && lines_[pos_].indent > indent; }

    // `if COND:`, `elif COND:` or `else:` at the start of a line.
    static bool starts_word(const std::string& t, const std::string& w) {
        return t.compare(0, w.size(), w) == 0 && (t.size() == w.size() || !is_ident_char(t[w.size()]) || t[w.size()] == ' ');
    }

    bool conditional_header(const std::string& text, const std::string& word, std::string& cond) const {
        if (!starts_word(text, word)) return false;
        const std::size_t colon = text.find(':', word.size());
        if (colon == std::string::npos) return false;
        if (word == "else") return trim(text.substr(word.size(), colon - word.size())).empty();
        cond = trim(text.substr(word.size(), colon - word.size()));
        return true;
    }

    // A block of statements below the line at `parent_indent`. `kind` selects the statements.
    template <typename Item, typename Stmt>
    bool suite(int parent_indent, std::vector<Item>& out, Stmt stmt, std::string& error) {
        if (!in_block(parent_indent)) {
            error = path_ + ": пустой блок";
            if (pos_ > 0) error = where(lines_[pos_ - 1]) + ": пустой блок";
            return false;
        }
        const int indent = lines_[pos_].indent;
        while (in_block(parent_indent)) {
            const Line& l = lines_[pos_];
            if (l.indent != indent) return fail(l, "неверный отступ", error);
            if (!conditional_stmt(out, stmt, error)) return false;
        }
        return true;
    }

    // Parses one `if`/`elif`/`else` group at the current line; appends the items of the chosen branch.
    template <typename Item, typename Stmt>
    bool conditional_stmt(std::vector<Item>& out, Stmt stmt, std::string& error) {
        const Line& head = lines_[pos_];
        std::string cond;
        if (!conditional_header(head.text, "if", cond)) {
            return stmt(out, error);
        }
        struct Branch {
            bool is_else;
            std::string cond;
            std::vector<Item> items;
        };
        std::vector<Branch> branches;
        const int indent = head.indent;
        ++pos_;
        {
            Branch b{false, cond, {}};
            if (!suite(indent, b.items, stmt, error)) return false;
            branches.push_back(std::move(b));
        }
        while (pos_ < lines_.size() && lines_[pos_].indent == indent) {
            std::string c;
            const Line& l = lines_[pos_];
            if (conditional_header(l.text, "elif", c)) {
                ++pos_;
                Branch b{false, c, {}};
                if (!suite(indent, b.items, stmt, error)) return false;
                branches.push_back(std::move(b));
            } else if (conditional_header(l.text, "else", c)) {
                ++pos_;
                Branch b{true, "", {}};
                if (!suite(indent, b.items, stmt, error)) return false;
                branches.push_back(std::move(b));
                break;
            } else {
                break;
            }
        }
        for (Branch& b : branches) {
            if (b.is_else) {
                out.insert(out.end(), b.items.begin(), b.items.end());
                return true;
            }
            bool value = false;
            if (!condition_(b.cond, value, error)) {
                error = "условие `" + b.cond + "`: " + error;
                return false;
            }
            if (value) {
                out.insert(out.end(), b.items.begin(), b.items.end());
                return true;
            }
        }
        return true;
    }

    bool parse_top(std::vector<Fragment>& out, std::string& error) {
        while (pos_ < lines_.size()) {
            if (lines_[pos_].indent != 0) return fail(lines_[pos_], "неверный отступ", error);
            if (!conditional_stmt(out, [this](std::vector<Fragment>& o, std::string& e) { return fragment(o, e); }, error)) {
                return false;
            }
        }
        return true;
    }

    bool header(const std::string& text, const std::string& word, std::string& name) const {
        const std::string open = "[" + word + ":";
        if (text.compare(0, open.size(), open) != 0 || text.back() != ']') return false;
        name = trim(text.substr(open.size(), text.size() - open.size() - 1));
        return is_ident(name);
    }

    // [sections:NAME] / [scheme:NAME] / [mapping:NAME] with its `entries:` (or `archive:` and `entries:`) blocks.
    bool fragment(std::vector<Fragment>& out, std::string& error) {
        const Line head = lines_[pos_];
        Fragment f;
        std::string name;
        ++pos_;
        if (header(head.text, "sections", name)) {
            f.kind = FragmentKind::Sections;
            f.name = name;
            f.path = path_;
            if (!keyword_line("entries:", error)) return false;
            std::vector<std::string> entries;
            if (!suite(head.indent, entries, [this](std::vector<std::string>& o, std::string& e) { return section_entry(o, e); }, error)) return false;
            if (entries.empty()) return fail(head, "Sections entries shouldn't be empty", error);
            f.sections.insert(entries.begin(), entries.end());
            out.push_back(std::move(f));
            return true;
        }
        if (header(head.text, "scheme", name)) {
            f.kind = FragmentKind::Scheme;
            f.name = name;
            f.path = path_;
            if (!keyword_line("entries:", error)) return false;
            std::vector<std::pair<std::string, std::string>> entries;
            if (!suite(head.indent, entries, [this](std::vector<std::pair<std::string, std::string>>& o, std::string& e) { return scheme_entry(o, e); }, error)) return false;
            if (entries.empty()) return fail(head, "Scheme entries shouldn't be empty", error);
            f.scheme.insert(entries.begin(), entries.end());
            out.push_back(std::move(f));
            return true;
        }
        if (header(head.text, "mapping", name)) {
            f.kind = FragmentKind::Mapping;
            f.name = name;
            f.path = path_;
            if (pos_ >= lines_.size() || lines_[pos_].text.compare(0, 8, "archive:") != 0) {
                return fail(head, "ожидается archive:", error);
            }
            const Line archive_line = lines_[pos_];
            const std::string same_line = trim(archive_line.text.substr(8));
            std::vector<std::string> archives;
            if (!same_line.empty()) {
                archives.push_back(same_line);
                ++pos_;
            } else {
                ++pos_;
                if (!suite(archive_line.indent, archives, [this](std::vector<std::string>& o, std::string& e) { return archive_entry(o, e); }, error)) return false;
            }
            if (archives.size() != 1) return fail(head, "Could only specify one archive file in one mapping fragment", error);
            if (!archive_name_ok(archives[0])) return fail(archive_line, "ожидается имя архива", error);
            f.archive = archives[0];
            if (!keyword_line("entries:", error)) return false;
            std::vector<MappingStmt> stmts;
            if (!suite(head.indent, stmts, [this](std::vector<MappingStmt>& o, std::string& e) { return mapping_entry(o, e); }, error)) return false;
            for (const MappingStmt& st : stmts) {
                f.entries.insert(st.entry);
                if (!st.flags.empty()) {
                    auto& dst = f.flags[st.entry];
                    dst.insert(dst.end(), st.flags.begin(), st.flags.end());
                }
            }
            out.push_back(std::move(f));
            return true;
        }
        return fail(head, "ожидается [sections:], [scheme:] или [mapping:]", error);
    }

    // The `entries:` / `archive:` line that follows a fragment header.
    bool keyword_line(const std::string& kw, std::string& error) {
        if (pos_ >= lines_.size() || lines_[pos_].text != kw) {
            if (pos_ >= lines_.size()) error = path_ + ": ожидается " + kw;
            else error = where(lines_[pos_]) + ": ожидается " + kw;
            return false;
        }
        ++pos_;
        return true;
    }

    bool section_entry(std::vector<std::string>& out, std::string& error) {
        const Line& l = lines_[pos_];
        std::string t = l.text;
        bool plus = !t.empty() && t.back() == '+';
        std::string base = plus ? t.substr(0, t.size() - 1) : t;
        if (base.empty() || !(std::isalpha(static_cast<unsigned char>(base[0])) || base[0] == '_' || base[0] == '.')) {
            return fail(l, "ожидается имя секции", error);
        }
        for (char c : base) {
            if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '_' || c == '-')) {
                return fail(l, "ожидается имя секции", error);
            }
        }
        out.push_back(t);
        ++pos_;
        return true;
    }

    bool scheme_entry(std::vector<std::pair<std::string, std::string>>& out, std::string& error) {
        const Line& l = lines_[pos_];
        Cursor c{l.text};
        std::string from, to;
        if (!c.ident(from) || !c.eat("->") || !c.ident(to) || !c.at_end()) return fail(l, "ожидается sections -> target", error);
        out.emplace_back(from, to);
        ++pos_;
        return true;
    }

    static bool archive_name_ok(const std::string& t) {
        if (t == "*") return true;
        if (t.empty()) return false;
        for (char c : t) {
            if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_' || c == '$' || c == '+')) return false;
        }
        return true;
    }

    bool archive_entry(std::vector<std::string>& out, std::string& error) {
        const Line& l = lines_[pos_];
        if (!archive_name_ok(l.text)) return fail(l, "ожидается имя архива", error);
        out.push_back(l.text);
        ++pos_;
        return true;
    }

    struct MappingStmt {
        MappingEntry entry;
        std::vector<Flag> flags;
    };

    // obj[:symbol] (scheme) or * (scheme), optionally followed by `; flags`.
    bool mapping_entry(std::vector<MappingStmt>& out, std::string& error) {
        const Line head = lines_[pos_];
        ++pos_;
        Cursor c{head.text};
        std::string obj, sym, scheme;
        if (c.eat("*")) {
            obj = "*";
        } else {
            if (!obj_name(c, obj)) return fail(head, "ожидается объект (scheme)", error);
            if (c.eat(":")) {
                if (!c.ident(sym)) return fail(head, "ожидается символ", error);
            }
        }
        if (!c.eat("(") || !c.ident(scheme) || !c.eat(")")) return fail(head, "ожидается (scheme)", error);
        MappingStmt st;
        st.entry = MappingEntry{obj, sym, scheme};
        if (c.eat(";")) {
            std::string flags_text = trim(c.s.substr(c.p));
            // The flag list may start on the next line; it continues on following lines after a comma.
            if (flags_text.empty()) {
                if (pos_ >= lines_.size()) return fail(head, "ожидается флаг", error);
                flags_text = lines_[pos_].text;
                ++pos_;
            }
            while (pos_ < lines_.size() && flags_text.back() == ',') {
                flags_text += " " + lines_[pos_].text;
                ++pos_;
            }
            std::string msg;
            if (!parse_flags(flags_text, st.flags, msg)) return fail(head, msg, error);
        } else if (!c.at_end()) {
            return fail(head, "лишний текст в записи", error);
        }
        out.push_back(std::move(st));
        return true;
    }

    // Object names may contain `-`, which identifiers do not.
    static bool obj_name(Cursor& c, std::string& out) {
        c.skip();
        if (c.p >= c.s.size() || !(std::isalpha(static_cast<unsigned char>(c.s[c.p])) || c.s[c.p] == '_')) return false;
        std::size_t e = c.p;
        while (e < c.s.size() && (is_ident_char(c.s[e]) || c.s[e] == '-')) ++e;
        out = c.s.substr(c.p, e - c.p);
        c.p = e;
        return true;
    }

    // section->target FLAG FLAG, section->target FLAG
    bool parse_flags(const std::string& text, std::vector<Flag>& out, std::string& error) {
        Cursor c{text};
        while (true) {
            Flag f;
            if (!c.ident(f.section) || !c.eat("->") || !c.ident(f.target)) {
                error = "ожидается section->target";
                return false;
            }
            int count = 0;
            while (true) {
                EntryFlag ef;
                if (!flag_item(c, ef, error)) {
                    if (!error.empty()) return false;
                    break;
                }
                f.flags.push_back(ef);
                ++count;
            }
            if (count == 0) {
                error = "ожидается флаг";
                return false;
            }
            out.push_back(std::move(f));
            if (c.at_end()) return true;
            if (!c.eat(",")) {
                error = "ожидается ',' между флагами";
                return false;
            }
        }
    }

    // One of SURROUND(sym), ALIGN(n[, pre][, post]), KEEP(), SORT([kw[, kw]]). Returns false without error when none is next.
    bool flag_item(Cursor& c, EntryFlag& ef, std::string& error) {
        const std::size_t save = c.p;
        if (c.keyword("SURROUND")) {
            ef.kind = EntryFlag::Kind::Surround;
            std::string sym;
            if (!c.eat("(") || !c.ident(sym) || !c.eat(")")) {
                error = "ожидается SURROUND(symbol)";
                return false;
            }
            ef.symbol = sym;
            ef.pre = ef.post = true;
            return true;
        }
        if (c.keyword("ALIGN")) {
            ef.kind = EntryFlag::Kind::Align;
            if (!c.eat("(") || !c.number(ef.alignment)) {
                error = "ожидается ALIGN(n)";
                return false;
            }
            bool has_pre = false, has_post = false;
            std::size_t mark = c.p;
            if (c.eat(",") && c.keyword("pre")) has_pre = true;
            else c.p = mark;
            mark = c.p;
            if (c.eat(",") && c.keyword("post")) has_post = true;
            else c.p = mark;
            if (!c.eat(")")) {
                error = "ожидается ')' в ALIGN";
                return false;
            }
            if (!has_post) {
                ef.pre = true;
                ef.post = false;
            } else if (!has_pre) {
                ef.pre = false;
                ef.post = true;
            } else {
                ef.pre = true;
                ef.post = true;
            }
            return true;
        }
        if (c.keyword("KEEP")) {
            if (!c.eat("(") || !c.eat(")")) {
                error = "ожидается KEEP()";
                return false;
            }
            ef.kind = EntryFlag::Kind::Keep;
            return true;
        }
        if (c.keyword("SORT")) {
            ef.kind = EntryFlag::Kind::Sort;
            if (!c.eat("(")) {
                error = "ожидается SORT(";
                return false;
            }
            std::string first, second;
            if (sort_key(c, first)) {
                if (c.eat(",")) {
                    if (!sort_key(c, second)) {
                        error = "ожидается ключ SORT";
                        return false;
                    }
                }
            }
            if (!c.eat(")")) {
                error = "ожидается ')' в SORT";
                return false;
            }
            ef.first = first;
            ef.second = second;
            return true;
        }
        c.p = save;
        return false;
    }

    static bool sort_key(Cursor& c, std::string& out) {
        for (const char* kw : {"name", "alignment", "init_priority"}) {
            if (c.keyword(kw)) {
                out = kw;
                return true;
            }
        }
        return false;
    }
};

} // namespace

bool parse_fragment_file(const std::string& path, const ConditionFn& condition, std::vector<Fragment>& out,
                         std::string& error) {
    FileParser p(path, condition);
    if (!p.load(error)) return false;
    return p.parse(out, error);
}

} // namespace ldgen
