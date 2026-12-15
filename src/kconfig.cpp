#include "kconfig.hpp"

#include <cctype>
#include <fstream>
#include <sstream>

namespace kconfig {

namespace {

std::string trim(const std::string& s) {
    const char* ws = " \t\r\n";
    const auto b = s.find_first_not_of(ws);
    if (b == std::string::npos) return {};
    const auto e = s.find_last_not_of(ws);
    return s.substr(b, e - b + 1);
}

bool is_space(char c) {
    return c == ' ' || c == '\t';
}

// The line without a trailing `# comment`; a `#` inside quotes is part of the text.
std::string strip_comment(const std::string& line) {
    char quote = 0;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (quote) {
            if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '#') {
            return line.substr(0, i);
        }
    }
    return line;
}

// Next word of a line and the rest after it.
std::string first_word(const std::string& line, std::string& rest) {
    const std::string t = trim(line);
    std::size_t end = 0;
    while (end < t.size() && !is_space(t[end]) && t[end] != '(') ++end;
    rest = trim(t.substr(end));
    return t.substr(0, end);
}

// A double- or single-quoted string at the start of `text`; `rest` gets what follows it.
bool quoted(const std::string& text, std::string& value, std::string& rest) {
    const std::string t = trim(text);
    if (t.empty() || (t[0] != '"' && t[0] != '\'')) return false;
    const char q = t[0];
    value.clear();
    for (std::size_t i = 1; i < t.size(); ++i) {
        if (t[i] == '\\' && i + 1 < t.size()) {
            value += t[++i];
        } else if (t[i] == q) {
            rest = trim(t.substr(i + 1));
            return true;
        } else {
            value += t[i];
        }
    }
    return false;
}

// Splits "EXPR if COND" at the last ` if ` that is outside quotes.
void split_if(const std::string& text, std::string& value, std::string& cond) {
    const std::string t = trim(text);
    const std::size_t pos = t.find(" if ");
    if (pos == std::string::npos) {
        value = t;
        cond.clear();
    } else {
        value = trim(t.substr(0, pos));
        cond = trim(t.substr(pos + 4));
    }
}

std::string join_and(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    return "(" + a + ") && (" + b + ")";
}

// Expands $(NAME) and $NAME with the given environment; unknown names become empty.
std::string expand_env(const std::string& text, const std::vector<std::pair<std::string, std::string>>& env) {
    std::string out;
    auto lookup = [&env](const std::string& name) {
        for (const auto& kv : env) {
            if (kv.first == name) return kv.second;
        }
        return std::string();
    };
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '$' && i + 1 < text.size() && text[i + 1] != '(' && (std::isalpha(static_cast<unsigned char>(text[i + 1])) || text[i + 1] == '_')) {
            std::size_t end = i + 1;
            while (end < text.size() && (std::isalnum(static_cast<unsigned char>(text[end])) || text[end] == '_')) ++end;
            out += lookup(text.substr(i + 1, end - i - 1));
            i = end - 1;
            continue;
        }
        if (text[i] == '$' && i + 1 < text.size() && text[i + 1] == '(') {
            const std::size_t close = text.find(')', i + 2);
            if (close != std::string::npos) {
                const std::string name = text.substr(i + 2, close - i - 2);
                for (const auto& kv : env) {
                    if (kv.first == name) out += kv.second;
                }
                i = close;
                continue;
            }
        }
        out += text[i];
    }
    return out;
}

Type type_of(const std::string& word) {
    if (word == "bool") return Type::Bool;
    if (word == "tristate") return Type::Tristate;
    if (word == "string") return Type::String;
    if (word == "int") return Type::Int;
    if (word == "hex") return Type::Hex;
    if (word == "float") return Type::Float;
    return Type::Unknown;
}

struct Scope {
    enum class Kind { Menu, Choice, If } kind;
    int index = -1;     // menu or choice index
    std::string cond;   // `if` condition, or the depends of a menu
};

class Parser {
public:
    Parser(Database& db, const std::string& srctree, const std::vector<std::pair<std::string, std::string>>& env)
        : db_(db), srctree_(srctree), env_(env) {}

    bool file(const std::string& path, const std::string& base_dir, std::string& error);

private:
    Database& db_;
    std::string srctree_;
    std::vector<std::pair<std::string, std::string>> env_;
    std::vector<Scope> scopes_;
    std::string file_;
    std::vector<std::string> lines_;
    std::size_t pos_ = 0;
    std::string error_;

    std::string scope_depends() const;
    int current_menu() const;
    int current_choice() const;

    bool statement(const std::string& line, std::size_t line_no, std::string& error);
    bool config_block(Symbol& sym, std::string& error);
    bool property(Symbol& sym, const std::string& line, std::string& error);
    void read_help(std::string& out);
};

std::string Parser::scope_depends() const {
    std::string out;
    for (const Scope& s : scopes_) {
        if (s.kind == Scope::Kind::If || s.kind == Scope::Kind::Menu) out = join_and(out, s.cond);
    }
    return out;
}

int Parser::current_menu() const {
    for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
        if (it->kind == Scope::Kind::Menu) return it->index;
    }
    return -1;
}

int Parser::current_choice() const {
    for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
        if (it->kind == Scope::Kind::Choice) return it->index;
    }
    return -1;
}

// A line that starts a new entry ends the property list of the current config.
bool starts_entry(const std::string& word) {
    static const char* const kEntries[] = {"config", "menuconfig", "choice", "endchoice", "menu", "endmenu",
                                           "if", "endif", "source", "rsource", "osource", "orsource", "comment", "mainmenu"};
    for (const char* e : kEntries) {
        if (word == e) return true;
    }
    return false;
}

bool Parser::file(const std::string& path, const std::string& base_dir, std::string& error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "не открыт Kconfig: " + path;
        return false;
    }
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const std::string saved_file = file_;
    const std::vector<std::string> saved_lines = lines_;
    const std::size_t saved_pos = pos_;
    file_ = path;
    lines_.clear();
    std::string current;
    std::istringstream stream(text);
    std::string raw;
    while (std::getline(stream, raw)) {
        if (!raw.empty() && raw.back() == '\r') raw.pop_back();
        if (!raw.empty() && raw.back() == '\\') {
            current += raw.substr(0, raw.size() - 1);
            continue;
        }
        lines_.push_back(current + raw);
        current.clear();
    }
    (void)base_dir;

    bool ok = true;
    for (pos_ = 0; pos_ < lines_.size() && ok; ++pos_) {
        const std::string line = trim(lines_[pos_]);
        if (line.empty() || line[0] == '#') continue;
        ok = statement(lines_[pos_], pos_ + 1, error_);
    }
    if (!ok) error = error_;
    file_ = saved_file;
    lines_ = saved_lines;
    pos_ = saved_pos;
    return ok;
}

bool Parser::statement(const std::string& raw_line, std::size_t line_no, std::string& error) {
    const std::string line = strip_comment(raw_line);
    std::string rest;
    const std::string word = first_word(line, rest);
    (void)line_no;

    if (word == "mainmenu") {
        std::string title, after;
        if (quoted(rest, title, after)) db_.mainmenu = title;
        return true;
    }
    if (word == "menu") {
        Menu m;
        std::string title, after;
        if (!quoted(rest, title, after)) {
            error = file_ + ": menu без названия";
            return false;
        }
        m.title = title;
        m.depends = scope_depends();
        m.parent = current_menu();
        m.file = file_;
        m.line = static_cast<int>(pos_ + 1);
        db_.menus.push_back(m);
        const int index = static_cast<int>(db_.menus.size()) - 1;
        scopes_.push_back(Scope{Scope::Kind::Menu, index, ""});
        // `depends on` lines right after `menu` belong to the menu.
        for (std::size_t i = pos_ + 1; i < lines_.size(); ++i) {
            const std::string t = trim(lines_[i]);
            if (t.empty() || t[0] == '#') continue;
            std::string r;
            const std::string w = first_word(t, r);
            if (w == "depends") {
                std::string dep;
                if (first_word(r, dep) == "on") {
                    std::string expr = trim(r.substr(2));
                    db_.menus[static_cast<std::size_t>(index)].depends = join_and(db_.menus[static_cast<std::size_t>(index)].depends, expr);
                    scopes_.back().cond = join_and(scopes_.back().cond, expr);
                    pos_ = i;
                    continue;
                }
            }
            break;
        }
        return true;
    }
    if (word == "endmenu") {
        for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
            if (it->kind == Scope::Kind::Menu) {
                scopes_.erase(std::next(it).base());
                return true;
            }
        }
        error = file_ + ": endmenu без menu";
        return false;
    }
    if (word == "choice") {
        Choice c;
        std::string title, after;
        if (quoted(rest, title, after)) c.prompt = title;
        c.menu = current_menu();
        c.depends = scope_depends();
        c.file = file_;
        c.line = static_cast<int>(pos_ + 1);
        db_.choices.push_back(c);
        scopes_.push_back(Scope{Scope::Kind::Choice, static_cast<int>(db_.choices.size()) - 1, ""});
        return true;
    }
    if (word == "endchoice") {
        for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
            if (it->kind == Scope::Kind::Choice) {
                scopes_.erase(std::next(it).base());
                return true;
            }
        }
        error = file_ + ": endchoice без choice";
        return false;
    }
    if (word == "if") {
        scopes_.push_back(Scope{Scope::Kind::If, -1, rest});
        return true;
    }
    if (word == "endif") {
        for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
            if (it->kind == Scope::Kind::If) {
                scopes_.erase(std::next(it).base());
                return true;
            }
        }
        error = file_ + ": endif без if";
        return false;
    }
    if (word == "source" || word == "rsource" || word == "osource" || word == "orsource") {
        const bool relative = word == "rsource" || word == "orsource";
        const bool optional = word[0] == 'o';
        std::string path;
        std::string after;
        if (!quoted(rest, path, after)) {
            error = file_ + ": source без имени файла";
            return false;
        }
        path = expand_env(path, env_);
        std::string full = path;
        if (!path.empty() && path[0] != '/') {
            full = relative
                ? (file_.find('/') == std::string::npos ? path : file_.substr(0, file_.rfind('/') + 1) + path)
                : srctree_ + "/" + path;
        }
        std::error_code ec;
        std::ifstream probe(full);
        if (!probe) {
            if (optional) return true;
            error = file_ + ": не найден " + full;
            return false;
        }
        probe.close();
        return file(full, "", error);
    }
    if (word == "config" || word == "menuconfig") {
        Symbol sym;
        const auto hash = rest.find('#');
        sym.name = trim(hash == std::string::npos ? rest : rest.substr(0, hash));
        if (sym.name.empty()) {
            error = file_ + ": config без имени";
            return false;
        }
        sym.menuconfig = word == "menuconfig";
        sym.menu = current_menu();
        sym.choice = current_choice();
        sym.file = file_;
        sym.line = static_cast<int>(pos_ + 1);
        sym.depends = scope_depends();
        return config_block(sym, error);
    }
    if (word == "comment" || word == "visible") {
        // A comment may carry `depends on` / `visible if` lines; they do not define symbols.
        while (word == "comment" && pos_ + 1 < lines_.size()) {
            std::string r;
            const std::string next = first_word(lines_[pos_ + 1], r);
            if (next != "depends" && next != "visible") break;
            ++pos_;
        }
        return true;
    }
    if (word == "depends" && !scopes_.empty() && scopes_.back().kind == Scope::Kind::Menu) {
        std::string on;
        if (first_word(rest, on) == "on") {
            const std::string expr = trim(rest.substr(2));
            Menu& menu = db_.menus[static_cast<std::size_t>(scopes_.back().index)];
            menu.depends = join_and(menu.depends, expr);
            scopes_.back().cond = join_and(scopes_.back().cond, expr);
            return true;
        }
    }
    if (current_choice() >= 0) {
        Choice& choice = db_.choices[static_cast<std::size_t>(current_choice())];
        if (word == "prompt" || type_of(word) != Type::Unknown) {
            std::string prompt, after;
            if (quoted(rest, prompt, after)) choice.prompt = prompt;
            return true;
        }
        if (word == "depends") {
            std::string on;
            if (first_word(rest, on) == "on") choice.depends = join_and(choice.depends, trim(rest.substr(2)));
            return true;
        }
        if (word == "default") {
            Clause c;
            split_if(rest, c.expr, c.cond);
            choice.defaults.push_back(c);
            return true;
        }
        if (word == "optional") {
            return true;
        }
        if (word == "help" || word == "---help---") {
            std::string skipped;
            read_help(skipped);
            return true;
        }
    }
    if (word == "help" || word == "---help---") {
        // Help of a menu or a comment: not used for symbols.
        std::string skipped;
        read_help(skipped);
        return true;
    }
    // Anything else inside a config block was consumed by config_block; here it is an error.
    error = file_ + ":" + std::to_string(pos_ + 1) + ": неизвестная строка: " + trim(line);
    return false;
}

bool Parser::config_block(Symbol& sym, std::string& error) {
    // Properties follow on the lines after `config`, until a line that starts another entry.
    for (pos_ = pos_ + 1; pos_ < lines_.size(); ++pos_) {
        const std::string line = trim(lines_[pos_]);
        if (line.empty() || line[0] == '#') continue;
        std::string rest;
        const std::string word = first_word(line, rest);
        if (starts_entry(word)) {
            --pos_;  // the caller's loop advances past this line itself
            break;
        }
        if (!property(sym, lines_[pos_], error)) return false;
    }
    // A symbol may be defined in several places; Kconfig merges them into one.
    for (Symbol& known : db_.symbols) {
        if (known.name != sym.name) continue;
        if (known.type == Type::Unknown) known.type = sym.type;
        if (known.prompt.empty()) {
            known.prompt = sym.prompt;
            known.prompt_cond = sym.prompt_cond;
        }
        if (known.help.empty()) known.help = sym.help;
        if (known.env.empty()) known.env = sym.env;
        known.defaults.insert(known.defaults.end(), sym.defaults.begin(), sym.defaults.end());
        known.selects.insert(known.selects.end(), sym.selects.begin(), sym.selects.end());
        known.implies.insert(known.implies.end(), sym.implies.begin(), sym.implies.end());
        known.ranges.insert(known.ranges.end(), sym.ranges.begin(), sym.ranges.end());
        return true;
    }
    db_.symbols.push_back(sym);
    return true;
}

void Parser::read_help(std::string& out) {
    out.clear();
    std::size_t indent = std::string::npos;
    std::size_t i = pos_ + 1;
    for (; i < lines_.size(); ++i) {
        const std::string& raw = lines_[i];
        const std::string t = trim(raw);
        if (t.empty()) {
            out += "\n";
            continue;
        }
        const std::size_t ind = raw.find_first_not_of(" \t");
        if (indent == std::string::npos) indent = ind;
        if (ind < indent) break;
        out += trim(raw) + "\n";
    }
    pos_ = i - 1;
}

bool Parser::property(Symbol& sym, const std::string& raw_line, std::string& error) {
    const std::string line = strip_comment(raw_line);
    std::string rest;
    const std::string word = first_word(line, rest);

    const Type t = type_of(word);
    if (t != Type::Unknown) {
        if (sym.type != Type::Unknown && sym.type != t) {
            error = file_ + ":" + std::to_string(pos_ + 1) + ": у символа " + sym.name + " два типа";
            return false;
        }
        sym.type = t;
        if (!rest.empty()) {
            std::string prompt, after;
            if (quoted(rest, prompt, after)) {
                sym.prompt = prompt;
                std::string dummy;
                split_if(after, dummy, sym.prompt_cond);
                if (after.rfind("if ", 0) == 0) sym.prompt_cond = trim(after.substr(3));
            }
        }
        return true;
    }
    if (word == "prompt") {
        std::string prompt, after;
        if (!quoted(rest, prompt, after)) {
            error = file_ + ":" + std::to_string(pos_ + 1) + ": prompt без строки";
            return false;
        }
        sym.prompt = prompt;
        sym.prompt_cond = after.rfind("if ", 0) == 0 ? trim(after.substr(3)) : std::string();
        return true;
    }
    if (word == "default") {
        Clause c;
        split_if(rest, c.expr, c.cond);
        sym.defaults.push_back(c);
        return true;
    }
    if (word == "def_bool" || word == "def_tristate" || word == "def_int" || word == "def_hex" || word == "def_string" || word == "def_float") {
        if (word == "def_bool") sym.type = Type::Bool;
        else if (word == "def_tristate") sym.type = Type::Tristate;
        else if (word == "def_int") sym.type = Type::Int;
        else if (word == "def_hex") sym.type = Type::Hex;
        else if (word == "def_string") sym.type = Type::String;
        else sym.type = Type::Float;
        Clause c;
        split_if(rest, c.expr, c.cond);
        sym.defaults.push_back(c);
        return true;
    }
    if (word == "depends") {
        std::string on;
        if (first_word(rest, on) != "on") {
            error = file_ + ":" + std::to_string(pos_ + 1) + ": ожидалось depends on";
            return false;
        }
        sym.depends = join_and(sym.depends, trim(rest.substr(2)));
        return true;
    }
    if (word == "select" || word == "imply") {
        Clause c;
        split_if(rest, c.expr, c.cond);
        (word == "select" ? sym.selects : sym.implies).push_back(c);
        return true;
    }
    if (word == "range") {
        sym.ranges.push_back(rest);
        return true;
    }
    if (word == "help" || word == "---help---") {
        read_help(sym.help);
        return true;
    }
    if (word == "option") {
        std::string opt;
        const std::string r = trim(rest);
        const auto eq = r.find('=');
        if (eq != std::string::npos && trim(r.substr(0, eq)) == "env") {
            std::string value, after;
            if (quoted(r.substr(eq + 1), value, after)) {
                sym.env = value;
                // kconfiglib: a variable that is set in the environment is a default of the symbol.
                for (const auto& kv : env_) {
                    if (kv.first == value) sym.defaults.push_back(Clause{kv.second, ""});
                }
            }
        }
        return true;
    }
    if (word == "set") {
        std::string body = trim(rest);
        std::string kind;
        std::string after_kind = body;
        if (body.rfind("default ", 0) == 0) {
            kind = "default";
            after_kind = trim(body.substr(8));
        }
        Assignment a;
        std::string assign;
        split_if(after_kind, assign, a.cond);
        const auto eq = assign.find('=');
        if (eq == std::string::npos) {
            error = file_ + ":" + std::to_string(pos_ + 1) + ": set без знака =";
            return false;
        }
        a.symbol = trim(assign.substr(0, eq));
        a.value = trim(assign.substr(eq + 1));
        a.file = file_;
        a.line = static_cast<int>(pos_ + 1);
        db_.assignments.push_back(a);
        return true;
    }
    if (word == "visible" || word == "modules" || word == "optional") {
        return true;
    }
    error = file_ + ":" + std::to_string(pos_ + 1) + ": неизвестное свойство: " + word;
    return false;
}

} // namespace

bool parse(const std::string& path, const std::string& srctree, const std::vector<std::pair<std::string, std::string>>& env,
           Database& db, std::string& error) {
    Parser parser(db, srctree, env);
    return parser.file(path, srctree, error);
}

} // namespace kconfig
