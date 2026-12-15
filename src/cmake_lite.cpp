#include "cmake_lite.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>
#include <system_error>

namespace fs = std::filesystem;

namespace cmake {

namespace {

// Stand-ins for an escaped ';' and '$' between parsing and expansion: an escaped ';' must not split
// a list and an escaped '$' must not start a variable reference.
constexpr char kSemi = '\x1f';
constexpr char kDollar = '\x1e';

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string upper(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::string unprotect(std::string s) {
    for (char& c : s) {
        if (c == kSemi) c = ';';
        else if (c == kDollar) c = '$';
    }
    return s;
}

std::vector<std::string> split_list(const std::string& s) {
    std::vector<std::string> out;
    if (s.empty()) return out;
    std::string cur;
    for (char c : s) {
        if (c == ';') {
            out.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    out.push_back(cur);
    // A trailing separator does not add an empty item.
    if (out.back().empty()) out.pop_back();
    return out;
}

std::string join_list(const std::vector<std::string>& items) {
    std::string out;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i) out += ';';
        out += items[i];
    }
    return out;
}

struct Arg {
    std::string text;  // escapes resolved, variable references not yet expanded
    bool quoted = false;
};

struct Command {
    std::string name;
    std::vector<Arg> args;
    int line = 0;
};

// Reads CMake source into commands. Parentheses inside an argument list are arguments of their own,
// as the if() expression syntax needs them.
class Parser {
public:
    explicit Parser(std::string src) : src_(std::move(src)) {}

    bool parse(std::vector<Command>& out, std::string& error) {
        while (true) {
            skip_blank();
            if (at_end()) break;
            if (!is_name_start(peek())) return fail(error, "ожидалось имя команды");
            Command cmd;
            cmd.line = line_;
            while (!at_end() && is_name_char(peek())) cmd.name += src_[pos_++];
            while (!at_end() && (peek() == ' ' || peek() == '\t')) ++pos_;
            if (at_end() || peek() != '(') return fail(error, "после «" + cmd.name + "» ожидалась «(»");
            ++pos_;
            if (!read_args(cmd, error)) return false;
            out.push_back(std::move(cmd));
        }
        return true;
    }

private:
    std::string src_;
    std::size_t pos_ = 0;
    int line_ = 1;

    bool at_end() const { return pos_ >= src_.size(); }
    char peek(std::size_t ahead = 0) const { return pos_ + ahead < src_.size() ? src_[pos_ + ahead] : '\0'; }

    static bool is_name_start(char c) { return std::isalpha(static_cast<unsigned char>(c)) || c == '_'; }
    static bool is_name_char(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

    bool fail(std::string& error, const std::string& what) const {
        error = "строка " + std::to_string(line_) + ": " + what;
        return false;
    }

    void advance() {
        if (src_[pos_] == '\n') ++line_;
        ++pos_;
    }

    // The number of '=' in a bracket opener "[==[" starting at `at`, plus one; zero when there is none.
    std::size_t bracket_level(std::size_t at) const {
        if (at >= src_.size() || src_[at] != '[') return 0;
        std::size_t p = at + 1;
        std::size_t level = 0;
        while (p < src_.size() && src_[p] == '=') {
            ++level;
            ++p;
        }
        return p < src_.size() && src_[p] == '[' ? level + 1 : 0;
    }

    void skip_blank() {
        while (!at_end()) {
            const char c = peek();
            if (std::isspace(static_cast<unsigned char>(c))) {
                advance();
            } else if (c == '#') {
                skip_comment();
            } else {
                break;
            }
        }
    }

    void skip_comment() {
        const std::size_t level = peek(1) == '[' ? bracket_level(pos_ + 1) : 0;
        if (level) {
            const std::string close = "]" + std::string(level - 1, '=') + "]";
            const std::size_t start = pos_ + level + 2;
            const std::size_t end = src_.find(close, start);
            const std::size_t stop = end == std::string::npos ? src_.size() : end + close.size();
            while (pos_ < stop) advance();
            return;
        }
        while (!at_end() && peek() != '\n') ++pos_;
    }

    bool read_args(Command& cmd, std::string& error) {
        int depth = 0;
        while (true) {
            while (!at_end()) {
                const char c = peek();
                if (std::isspace(static_cast<unsigned char>(c))) {
                    advance();
                } else if (c == '#') {
                    skip_comment();
                } else {
                    break;
                }
            }
            if (at_end()) return fail(error, "команда «" + cmd.name + "» не закрыта");
            const char c = peek();
            if (c == ')') {
                ++pos_;
                if (depth == 0) return true;
                --depth;
                cmd.args.push_back({")", false});
                continue;
            }
            if (c == '(') {
                ++depth;
                ++pos_;
                cmd.args.push_back({"(", false});
                continue;
            }
            if (c == '"') {
                std::string text;
                if (!read_quoted(text, error)) return false;
                cmd.args.push_back({text, true});
                continue;
            }
            if (c == '[' && bracket_level(pos_)) {
                std::string text;
                if (!read_bracket(text, error)) return false;
                cmd.args.push_back({text, true});
                continue;
            }
            std::string text;
            while (!at_end()) {
                const char d = peek();
                if (std::isspace(static_cast<unsigned char>(d)) || d == '(' || d == ')' || d == '"') break;
                if (d == '\\' && pos_ + 1 < src_.size()) {
                    ++pos_;
                    text += escaped(peek());
                    ++pos_;
                    continue;
                }
                text += d;
                ++pos_;
            }
            cmd.args.push_back({text, false});
        }
    }

    // The text an escape sequence stands for.
    static std::string escaped(char c) {
        switch (c) {
            case 'n': return "\n";
            case 't': return "\t";
            case 'r': return "\r";
            case ';': return std::string(1, kSemi);
            case '$': return std::string(1, kDollar);
            default: return std::string(1, c);
        }
    }

    bool read_quoted(std::string& text, std::string& error) {
        ++pos_;
        while (!at_end()) {
            const char c = peek();
            if (c == '"') {
                ++pos_;
                return true;
            }
            if (c == '\\' && pos_ + 1 < src_.size()) {
                ++pos_;
                text += escaped(peek());
                advance();
                continue;
            }
            text += c;
            advance();
        }
        return fail(error, "не закрыта кавычка");
    }

    bool read_bracket(std::string& text, std::string& error) {
        const std::size_t level = bracket_level(pos_) - 1;
        const std::string close = "]" + std::string(level, '=') + "]";
        const std::size_t start = pos_ + level + 2;
        const std::size_t end = src_.find(close, start);
        if (end == std::string::npos) return fail(error, "не закрыта скобочная строка");
        for (std::size_t p = start; p < end; ++p) {
            const char c = src_[p];
            if (c == ';') text += kSemi;
            else if (c == '$') text += kDollar;
            else text += c;
        }
        while (pos_ < end + close.size()) advance();
        return true;
    }
};

// A normalised directory path without the trailing separator that "dir/." leaves behind.
std::string normal_dir(const std::string& p) {
    std::string out = fs::u8path(p).lexically_normal().u8string();
    while (out.size() > 1 && out.back() == '/') out.pop_back();
    return out;
}

bool constant_true(const std::string& v) {
    const std::string u = upper(v);
    if (u == "ON" || u == "YES" || u == "TRUE" || u == "Y") return true;
    if (u == "OFF" || u == "NO" || u == "FALSE" || u == "N" || u == "IGNORE" || u == "NOTFOUND" || u.empty()) return false;
    if (u.size() > 9 && u.compare(u.size() - 9, 9, "-NOTFOUND") == 0) return false;
    if (std::all_of(u.begin(), u.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); })) {
        return std::atoll(u.c_str()) != 0;
    }
    return false;
}

int compare_versions(const std::string& a, const std::string& b) {
    auto parts = [](const std::string& v) {
        std::vector<int> out;
        std::stringstream ss(v);
        std::string part;
        while (std::getline(ss, part, '.')) out.push_back(std::atoi(part.c_str()));
        return out;
    };
    std::vector<int> x = parts(a), y = parts(b);
    const std::size_t n = std::max(x.size(), y.size());
    x.resize(n, 0);
    y.resize(n, 0);
    for (std::size_t i = 0; i < n; ++i) {
        if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    }
    return 0;
}

struct Flow {
    enum Kind { Normal, Break, Continue, Return };
    Kind kind = Normal;
};

struct Function {
    std::vector<std::string> params;
    std::vector<Command> body;
    bool macro = false;
};

class Runner {
public:
    Runner(Session& session, const std::map<std::string, std::string>& vars) : session_(session) {
        frames_.push_back(Frame{});
        frames_.back().vars = vars;
    }

    // Runs a file in the current frame. Syntax errors and message(FATAL_ERROR) end up in `error`.
    bool run_file(const std::string& path, std::string& out_error, bool optional = false) {
        std::ifstream in(path, std::ios::binary);
        if (!in) {
            if (optional) return true;
            out_error = "не открыт " + path;
            return false;
        }
        std::stringstream ss;
        ss << in.rdbuf();
        std::vector<Command> cmds;
        Parser parser(ss.str());
        std::string parse_error;
        if (!parser.parse(cmds, parse_error)) {
            out_error = path + ": " + parse_error;
            return false;
        }
        std::string run_error;
        const std::string saved_list_dir = get("CMAKE_CURRENT_LIST_DIR");
        set_var("CMAKE_CURRENT_LIST_DIR", fs::u8path(path).parent_path().u8string());
        run_block(cmds, 0, cmds.size(), run_error);
        set_var("CMAKE_CURRENT_LIST_DIR", saved_list_dir);
        if (!run_error.empty()) {
            out_error = path + ": " + run_error;
            return false;
        }
        return true;
    }

    void set_var(const std::string& name, const std::string& value) { frames_.back().vars[name] = value; }

    bool lookup(const std::string& name, std::string& value) const {
        for (auto it = frames_.rbegin(); it != frames_.rend(); ++it) {
            const auto found = it->vars.find(name);
            if (found != it->vars.end()) {
                value = found->second;
                return true;
            }
        }
        return false;
    }

    std::string get(const std::string& name) const {
        std::string v;
        return lookup(name, v) ? v : std::string();
    }

    // A path as the script wrote it, relative to the folder the script runs in (not normalised).
    std::string raw_path(const std::string& p) const {
        const fs::path path = fs::u8path(p);
        if (path.is_absolute()) return path.u8string();
        return (fs::u8path(get("CMAKE_CURRENT_SOURCE_DIR")) / path).u8string();
    }

    std::string resolve_path(const std::string& p) const {
        const fs::path path = fs::u8path(p);
        if (path.is_absolute()) return path.lexically_normal().u8string();
        return (fs::u8path(get("CMAKE_CURRENT_SOURCE_DIR")) / path).lexically_normal().u8string();
    }

    bool has_function(const std::string& name) const { return functions_.count(lower(name)) > 0; }

    Session& session_;
    Component* component = nullptr;   // the component being registered
    std::set<std::string>* skipped = nullptr;
    std::map<std::string, std::string>* props = nullptr;  // build and component properties
    std::string error;

    bool evaluate(const std::vector<std::string>& args, int line);

private:
    struct Frame {
        std::map<std::string, std::string> vars;
    };

    std::vector<Frame> frames_;
    std::map<std::string, Function> functions_;
    int depth_ = 0;

    // Expands ${name} and $ENV{name}, innermost first. Values are inserted as they are.
    std::string expand(const std::string& text) const {
        std::string out;
        for (std::size_t i = 0; i < text.size(); ++i) {
            const bool var = text[i] == '$' && i + 1 < text.size() && text[i + 1] == '{';
            const bool env = text.compare(i, 5, "$ENV{") == 0;
            if (!var && !env) {
                out += text[i];
                continue;
            }
            const std::size_t open = var ? i + 2 : i + 5;
            int nest = 0;
            std::size_t close = open;
            for (; close < text.size(); ++close) {
                if (text[close] == '$' && close + 1 < text.size() && text[close + 1] == '{') {
                    ++nest;
                    ++close;
                } else if (text[close] == '}') {
                    if (nest == 0) break;
                    --nest;
                }
            }
            if (close >= text.size()) {
                out += text[i];
                continue;
            }
            const std::string name = expand(text.substr(open, close - open));
            std::string value;
            if (env) {
                const char* e = std::getenv(name.c_str());
                value = e ? e : "";
            } else if (!lookup(name, value)) {
                value.clear();
            }
            out += value;
            i = close;
        }
        return out;
    }

    // Expanded arguments of a command. Unquoted arguments split into list items, quoted ones do not.
    std::vector<std::string> args_of(const Command& cmd) const {
        std::vector<std::string> out;
        for (const Arg& a : cmd.args) {
            const std::string text = expand(a.text);
            if (a.quoted) {
                out.push_back(unprotect(text));
                continue;
            }
            for (const std::string& piece : split_list(text)) {
                if (!piece.empty()) out.push_back(unprotect(piece));
            }
        }
        return out;
    }

    void fail(const std::string& what, int line) {
        if (error.empty()) error = "строка " + std::to_string(line) + ": " + what;
    }

    // Runs commands [begin, end). Control commands are interpreted here.
    Flow run_block(const std::vector<Command>& cmds, std::size_t begin, std::size_t end, std::string& err) {
        Flow result;
        if (++depth_ > 100) {
            --depth_;
            err = "слишком глубокая вложенность вызовов";
            return result;
        }
        for (std::size_t i = begin; i < end && error.empty();) {
            const Command& cmd = cmds[i];
            const std::string name = lower(cmd.name);
            if (name == "if") {
                i = run_if(cmds, i, end, result);
            } else if (name == "foreach") {
                i = run_foreach(cmds, i, end, result);
            } else if (name == "function" || name == "macro") {
                i = collect_function(cmds, i, end, name == "macro");
            } else if (name == "return") {
                result.kind = Flow::Return;
                break;
            } else if (name == "break") {
                result.kind = Flow::Break;
                break;
            } else if (name == "continue") {
                result.kind = Flow::Continue;
                break;
            } else {
                run_command(cmd);
                ++i;
            }
            if (result.kind != Flow::Normal) break;
        }
        --depth_;
        if (!error.empty() && err.empty()) err = error;
        return result;
    }

    // Index of the command that closes the block opened at `start`.
    std::size_t matching(const std::vector<Command>& cmds, std::size_t start, std::size_t end, const std::string& open,
                         const std::string& close) const {
        int level = 0;
        for (std::size_t i = start; i < end; ++i) {
            const std::string n = lower(cmds[i].name);
            if (n == open) ++level;
            if (n == close && --level == 0) return i;
        }
        return end;
    }

    std::size_t run_if(const std::vector<Command>& cmds, std::size_t start, std::size_t end, Flow& flow) {
        const std::size_t stop = matching(cmds, start, end, "if", "endif");
        std::vector<std::size_t> marks = {start};
        int level = 0;
        for (std::size_t i = start + 1; i < stop; ++i) {
            const std::string n = lower(cmds[i].name);
            if (n == "if") ++level;
            else if (n == "endif") --level;
            else if (level == 0 && (n == "elseif" || n == "else")) marks.push_back(i);
        }
        marks.push_back(stop);
        for (std::size_t b = 0; b + 1 < marks.size(); ++b) {
            const Command& head = cmds[marks[b]];
            const std::string n = lower(head.name);
            const bool taken = n == "else" ? true : evaluate(args_of(head), head.line);
            if (taken) {
                std::string err;
                flow = run_block(cmds, marks[b] + 1, marks[b + 1], err);
                break;
            }
        }
        return stop + 1;
    }

    std::size_t run_foreach(const std::vector<Command>& cmds, std::size_t start, std::size_t end, Flow& flow) {
        const std::size_t stop = matching(cmds, start, end, "foreach", "endforeach");
        const std::vector<std::string> args = args_of(cmds[start]);
        if (args.empty()) {
            fail("foreach без переменной", cmds[start].line);
            return stop + 1;
        }
        const std::string var = args[0];
        std::vector<std::string> items;
        if (args.size() >= 2 && args[1] == "RANGE") {
            const long long last = args.size() >= 3 ? std::atoll(args[2].c_str()) : 0;
            for (long long v = 0; v <= last; ++v) items.push_back(std::to_string(v));
        } else {
            std::size_t first = 1;
            if (args.size() >= 2 && args[1] == "IN") {
                first = 2;
                if (args.size() >= 3 && (args[2] == "LISTS" || args[2] == "ITEMS")) first = 3;
            }
            for (std::size_t i = first; i < args.size(); ++i) {
                for (const std::string& piece : split_list(args[i])) items.push_back(piece);
            }
        }
        for (const std::string& item : items) {
            set_var(var, item);
            std::string err;
            const Flow f = run_block(cmds, start + 1, stop, err);
            if (!err.empty() && error.empty()) error = err;
            if (f.kind == Flow::Break) break;
            if (f.kind == Flow::Continue) continue;
            if (f.kind == Flow::Return) {
                flow = f;
                break;
            }
        }
        return stop + 1;
    }

    std::size_t collect_function(const std::vector<Command>& cmds, std::size_t start, std::size_t end, bool macro) {
        const std::size_t stop = macro ? matching(cmds, start, end, "macro", "endmacro")
                                       : matching(cmds, start, end, "function", "endfunction");
        const std::vector<std::string> head = args_of(cmds[start]);
        if (!head.empty()) {
            Function f;
            f.macro = macro;
            f.params.assign(head.begin() + 1, head.end());
            f.body.assign(cmds.begin() + static_cast<long>(start) + 1, cmds.begin() + static_cast<long>(stop));
            functions_[lower(head[0])] = std::move(f);
        }
        return stop + 1;
    }

    void call_function(const Function& f, const std::vector<std::string>& args) {
        if (!f.macro) frames_.push_back(Frame{});
        const std::size_t named = std::min(f.params.size(), args.size());
        for (std::size_t i = 0; i < named; ++i) set_var(f.params[i], args[i]);
        for (std::size_t i = 0; i < args.size(); ++i) set_var("ARGV" + std::to_string(i), args[i]);
        std::string rest;
        for (std::size_t i = f.params.size(); i < args.size(); ++i) {
            if (!rest.empty()) rest += ';';
            rest += args[i];
        }
        set_var("ARGN", rest);
        set_var("ARGC", std::to_string(args.size()));
        set_var("ARGV", join_list(args));
        std::string err;
        run_block(f.body, 0, f.body.size(), err);
        if (!err.empty() && error.empty()) error = err;
        if (!f.macro) frames_.pop_back();
    }

    void run_command(const Command& cmd) {
        const std::string name = lower(cmd.name);
        const std::vector<std::string> args = args_of(cmd);
        const auto user = functions_.find(name);
        if (user != functions_.end()) {
            call_function(user->second, args);
            return;
        }
        builtin(name, args, cmd.line);
    }

    void builtin(const std::string& name, const std::vector<std::string>& args, int line);
    void builtin_list(const std::vector<std::string>& args);
    void builtin_string(const std::vector<std::string>& args);
    void builtin_file(const std::vector<std::string>& args);
    void builtin_include(const std::vector<std::string>& args, int line);
    void builtin_subdirectory(const std::vector<std::string>& args, int line);
    void builtin_parse_arguments(const std::vector<std::string>& args);
    void builtin_math(const std::vector<std::string>& args);
    void builtin_component(const std::string& name, const std::vector<std::string>& args, int line);
    void builtin_target(const std::string& name, const std::vector<std::string>& args);
};

// The if() expression: parentheses, NOT, unary and binary tests, AND, OR.
struct Evaluator {
    Runner& run;
    const std::vector<std::string>& t;
    std::size_t i = 0;
    bool ok = true;

    bool at(const char* word) const { return i < t.size() && t[i] == word; }

    std::string next() {
        if (i >= t.size()) {
            ok = false;
            return "";
        }
        return t[i++];
    }

    bool or_expr() {
        bool v = and_expr();
        while (at("OR")) {
            ++i;
            const bool r = and_expr();
            v = v || r;
        }
        return v;
    }

    bool and_expr() {
        bool v = not_expr();
        while (at("AND")) {
            ++i;
            const bool r = not_expr();
            v = v && r;
        }
        return v;
    }

    bool not_expr() {
        if (at("NOT")) {
            ++i;
            return !not_expr();
        }
        return primary();
    }

    bool primary() {
        if (at("(")) {
            ++i;
            const bool v = or_expr();
            if (at(")")) ++i;
            else ok = false;
            return v;
        }
        if (i >= t.size()) {
            ok = false;
            return false;
        }
        static const std::vector<std::string> unary = {"EXISTS", "COMMAND", "DEFINED", "IS_DIRECTORY",
                                                       "IS_ABSOLUTE", "POLICY", "TARGET", "IS_SYMLINK"};
        const std::string head = t[i];
        if (std::find(unary.begin(), unary.end(), head) != unary.end()) {
            ++i;
            const std::string arg = next();
            if (head == "DEFINED") {
                std::string v;
                return run.lookup(arg, v);
            }
            if (head == "EXISTS") return fs::exists(fs::u8path(run.resolve_path(arg)));
            if (head == "IS_DIRECTORY") return fs::is_directory(fs::u8path(run.resolve_path(arg)));
            if (head == "IS_SYMLINK") return fs::is_symlink(fs::u8path(run.resolve_path(arg)));
            if (head == "IS_ABSOLUTE") return fs::u8path(arg).is_absolute();
            if (head == "COMMAND") return run.has_function(arg);
            return false;
        }
        const std::string lhs = next();
        static const std::vector<std::string> binary = {
            "EQUAL", "LESS", "GREATER", "LESS_EQUAL", "GREATER_EQUAL", "STREQUAL", "STRLESS", "STRGREATER",
            "VERSION_LESS", "VERSION_GREATER", "VERSION_EQUAL", "VERSION_LESS_EQUAL", "VERSION_GREATER_EQUAL",
            "MATCHES", "IN_LIST"};
        if (i < t.size() && std::find(binary.begin(), binary.end(), t[i]) != binary.end()) {
            const std::string op = t[i++];
            const std::string rhs_text = next();
            // An operand that names a defined variable stands for that variable's value.
            auto deref = [this](const std::string& word) {
                std::string v;
                return run.lookup(word, v) ? v : word;
            };
            if (op == "IN_LIST") {
                std::string list;
                if (!run.lookup(rhs_text, list)) return false;
                const std::string item = deref(lhs);
                for (const std::string& piece : split_list(list)) {
                    if (piece == item) return true;
                }
                return false;
            }
            const std::string lhs_value = deref(lhs);
            const std::string rhs = deref(rhs_text);
            const double x = std::atof(lhs_value.c_str());
            const double y = std::atof(rhs.c_str());
            if (op == "EQUAL") return x == y;
            if (op == "LESS") return x < y;
            if (op == "GREATER") return x > y;
            if (op == "LESS_EQUAL") return x <= y;
            if (op == "GREATER_EQUAL") return x >= y;
            if (op == "STREQUAL") return lhs_value == rhs;
            if (op == "STRLESS") return lhs_value < rhs;
            if (op == "STRGREATER") return lhs_value > rhs;
            if (op == "VERSION_LESS") return compare_versions(lhs_value, rhs) < 0;
            if (op == "VERSION_GREATER") return compare_versions(lhs_value, rhs) > 0;
            if (op == "VERSION_EQUAL") return compare_versions(lhs_value, rhs) == 0;
            if (op == "VERSION_LESS_EQUAL") return compare_versions(lhs_value, rhs) <= 0;
            if (op == "VERSION_GREATER_EQUAL") return compare_versions(lhs_value, rhs) >= 0;
            try {
                return std::regex_search(lhs_value, std::regex(rhs));
            } catch (const std::regex_error&) {
                return false;
            }
        }
        // A single value: the value of a variable with that name, or the constant itself.
        std::string v;
        if (run.lookup(lhs, v)) return constant_true(v);
        return constant_true(lhs);
    }
};

} // namespace

bool Runner::evaluate(const std::vector<std::string>& args, int line) {
    if (args.empty()) return false;
    Evaluator ev{*this, args};
    const bool v = ev.or_expr();
    if (!ev.ok || ev.i != args.size()) {
        fail("некорректное условие if", line);
        return false;
    }
    return v;
}

void Runner::builtin(const std::string& name, const std::vector<std::string>& args, int line) {
    if (name == "set") {
        if (args.empty()) return;
        if (args.size() == 1) {
            // set(var) defines an empty value in the current scope; it does not expose the
            // parent scope's value the way unset(var) does.
            set_var(args[0], "");
            return;
        }
        std::string value;
        bool parent = false;
        for (std::size_t i = 1; i < args.size(); ++i) {
            if (args[i] == "CACHE") break;
            if (args[i] == "PARENT_SCOPE") {
                parent = true;
                break;
            }
            if (i > 1) value += ';';
            value += args[i];
        }
        if (parent && frames_.size() >= 2) frames_[frames_.size() - 2].vars[args[0]] = value;
        else set_var(args[0], value);
    } else if (name == "unset") {
        if (!args.empty()) frames_.back().vars.erase(args[0]);
    } else if (name == "list") {
        builtin_list(args);
    } else if (name == "string") {
        builtin_string(args);
    } else if (name == "file") {
        builtin_file(args);
    } else if (name == "get_filename_component") {
        if (args.size() < 3) return;
        const fs::path p = fs::u8path(args[1]);
        std::string out;
        if (args[2] == "NAME") out = p.filename().u8string();
        else if (args[2] == "NAME_WE") out = p.stem().u8string();
        else if (args[2] == "EXT") out = p.extension().u8string();
        else if (args[2] == "DIRECTORY" || args[2] == "PATH") out = p.parent_path().u8string();
        else if (args[2] == "ABSOLUTE" || args[2] == "REALPATH") out = resolve_path(args[1]);
        set_var(args[0], out);
    } else if (name == "message") {
        if (!args.empty() && args[0] == "FATAL_ERROR") {
            std::string text;
            for (std::size_t i = 1; i < args.size(); ++i) text += args[i];
            fail("message(FATAL_ERROR): " + text, line);
        }
    } else if (name == "option") {
        if (args.empty() || !get(args[0]).empty()) return;
        set_var(args[0], args.size() >= 3 && constant_true(args[2]) ? "ON" : "OFF");
    } else if (name == "include") {
        builtin_include(args, line);
    } else if (name == "add_subdirectory") {
        builtin_subdirectory(args, line);
    } else if (name == "cmake_parse_arguments") {
        builtin_parse_arguments(args);
    } else if (name == "math") {
        builtin_math(args);
    } else if (name == "idf_component_register" || name == "idf_component_optional_requires" ||
               name == "idf_build_get_property" || name == "idf_build_set_property" ||
               name == "idf_component_get_property" || name == "get_property" ||
               (name == "set_property" && (args.empty() || args[0] != "SOURCE"))) {
        builtin_component(name, args, line);
    } else if (component && (name == "target_sources" || name == "target_compile_definitions" ||
                             name == "target_compile_options" || name == "target_include_directories" ||
                             name == "target_link_options" || name == "target_link_libraries" ||
                             name == "target_linker_script" || name == "set_source_files_properties" ||
                             name == "idf_define_esp_err_codes" || name == "add_prebuilt_library" ||
                             name == "set_property" || name == "target_add_binary_data")) {
        builtin_target(name, args);
    } else if (name == "execute_process") {
        // Programs such as git are not run: their outputs stay empty, the result is a failure.
        for (std::size_t i = 0; i + 1 < args.size(); ++i) {
            if (args[i] == "OUTPUT_VARIABLE" || args[i] == "ERROR_VARIABLE") set_var(args[i + 1], "");
            if (args[i] == "RESULT_VARIABLE") set_var(args[i + 1], "1");
        }
    } else if (name == "spaces2list" && !args.empty()) {
        std::string value = get(args[0]);
        std::replace(value.begin(), value.end(), ' ', ';');
        set_var(args[0], value);
    } else if (name == "include_directories" && component) {
        for (const std::string& d : args) component->private_includes.push_back(raw_path(d));
    } else if (name == "add_prefix") {
        if (args.size() < 2) return;
        std::vector<std::string> out;
        // The items come through ${ARGN} in ESP-IDF's function, so a quoted list is split too.
        for (std::size_t i = 2; i < args.size(); ++i) {
            for (const std::string& piece : split_list(args[i])) out.push_back(args[1] + piece);
        }
        set_var(args[0], join_list(out));
    } else {
        // Other commands (project, cmake_minimum_required, add_library, custom commands) do not change
        // the component graph; they are listed in Session::skipped for review.
        skipped->insert(name);
    }
}

void Runner::builtin_list(const std::vector<std::string>& args) {
    if (args.size() < 2) return;
    const std::string& op = args[0];
    const std::string& var = args[1];
    std::vector<std::string> items = split_list(get(var));
    if (op == "APPEND") {
        items.insert(items.end(), args.begin() + 2, args.end());
        set_var(var, join_list(items));
    } else if (op == "PREPEND") {
        items.insert(items.begin(), args.begin() + 2, args.end());
        set_var(var, join_list(items));
    } else if (op == "INSERT" && args.size() >= 3) {
        const long long idx = std::atoll(args[2].c_str());
        const std::size_t at = std::min(static_cast<std::size_t>(std::max(0LL, idx)), items.size());
        items.insert(items.begin() + static_cast<long>(at), args.begin() + 3, args.end());
        set_var(var, join_list(items));
    } else if (op == "REMOVE_ITEM") {
        for (std::size_t i = 2; i < args.size(); ++i) {
            items.erase(std::remove(items.begin(), items.end(), args[i]), items.end());
        }
        set_var(var, join_list(items));
    } else if (op == "REMOVE_DUPLICATES") {
        std::vector<std::string> out;
        for (const std::string& s : items) {
            if (std::find(out.begin(), out.end(), s) == out.end()) out.push_back(s);
        }
        set_var(var, join_list(out));
    } else if (op == "SORT") {
        std::sort(items.begin(), items.end());
        set_var(var, join_list(items));
    } else if (op == "REVERSE") {
        std::reverse(items.begin(), items.end());
        set_var(var, join_list(items));
    } else if (op == "LENGTH" && args.size() >= 3) {
        set_var(args[2], std::to_string(items.size()));
    } else if (op == "GET" && args.size() >= 4) {
        std::vector<std::string> out;
        for (std::size_t i = 2; i + 1 < args.size(); ++i) {
            const long long idx = std::atoll(args[i].c_str());
            const long long real = idx < 0 ? static_cast<long long>(items.size()) + idx : idx;
            if (real >= 0 && real < static_cast<long long>(items.size())) out.push_back(items[static_cast<std::size_t>(real)]);
        }
        set_var(args.back(), join_list(out));
    } else if (op == "FIND" && args.size() >= 4) {
        const auto it = std::find(items.begin(), items.end(), args[2]);
        set_var(args[3], it == items.end() ? "-1" : std::to_string(it - items.begin()));
    } else if (op == "FILTER" && args.size() >= 5) {
        const bool include = args[2] == "INCLUDE";
        std::vector<std::string> out;
        for (const std::string& s : items) {
            bool m = false;
            try {
                m = std::regex_search(s, std::regex(args[4]));
            } catch (const std::regex_error&) {
            }
            if (m == include) out.push_back(s);
        }
        set_var(var, join_list(out));
    }
}

void Runner::builtin_string(const std::vector<std::string>& args) {
    if (args.size() < 2) return;
    const std::string& op = args[0];
    if (op == "REPLACE" && args.size() >= 4) {
        // string(REPLACE <match> <replace> <out> <input>...)
        std::string input;
        for (std::size_t i = 4; i < args.size(); ++i) input += args[i];
        std::string out;
        std::size_t p = 0;
        if (args[1].empty()) {
            out = input;
        } else {
            while (true) {
                const std::size_t f = input.find(args[1], p);
                if (f == std::string::npos) {
                    out += input.substr(p);
                    break;
                }
                out += input.substr(p, f - p) + args[2];
                p = f + args[1].size();
            }
        }
        set_var(args[3], out);
    } else if (op == "APPEND") {
        std::string value = get(args[1]);
        for (std::size_t i = 2; i < args.size(); ++i) value += args[i];
        set_var(args[1], value);
    } else if (op == "PREPEND") {
        std::string value;
        for (std::size_t i = 2; i < args.size(); ++i) value += args[i];
        set_var(args[1], value + get(args[1]));
    } else if (op == "TOLOWER" && args.size() >= 3) {
        set_var(args[2], lower(args[1]));
    } else if (op == "TOUPPER" && args.size() >= 3) {
        set_var(args[2], upper(args[1]));
    } else if (op == "LENGTH" && args.size() >= 3) {
        set_var(args[2], std::to_string(args[1].size()));
    } else if (op == "CONCAT") {
        std::string out;
        for (std::size_t i = 2; i < args.size(); ++i) out += args[i];
        set_var(args[1], out);
    } else if (op == "JOIN" && args.size() >= 3) {
        std::string out;
        for (std::size_t i = 3; i < args.size(); ++i) {
            if (i > 3) out += args[1];
            out += args[i];
        }
        set_var(args[2], out);
    } else if (op == "STRIP" && args.size() >= 3) {
        const std::string& s = args[1];
        const auto b = s.find_first_not_of(" \t\r\n");
        const auto e = s.find_last_not_of(" \t\r\n");
        set_var(args[2], b == std::string::npos ? "" : s.substr(b, e - b + 1));
    } else if (op == "FIND" && args.size() >= 4) {
        const std::size_t f = args[1].find(args[2]);
        set_var(args[3], std::to_string(f == std::string::npos ? -1 : static_cast<long long>(f)));
    } else if (op == "SUBSTRING" && args.size() >= 5) {
        const std::size_t b = static_cast<std::size_t>(std::max(0, std::atoi(args[2].c_str())));
        const int len = std::atoi(args[3].c_str());
        set_var(args[4], b >= args[1].size() ? "" : args[1].substr(b, len < 0 ? std::string::npos : static_cast<std::size_t>(len)));
    }
}

void Runner::builtin_file(const std::vector<std::string>& args) {
    if (args.size() < 2) return;
    if (args[0] == "GLOB" || args[0] == "GLOB_RECURSE") {
        const bool recurse = args[0] == "GLOB_RECURSE";
        std::vector<std::string> found;
        for (std::size_t i = 2; i < args.size(); ++i) {
            if (args[i] == "RECURSE" || args[i] == "FOLLOW_SYMLINKS" || args[i] == "LIST_DIRECTORIES") continue;
            const fs::path pattern = fs::u8path(resolve_path(args[i]));
            const std::string mask = pattern.filename().u8string();
            std::string re;
            for (char c : mask) {
                if (c == '*') re += ".*";
                else if (c == '?') re += ".";
                else if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-') re += c;
                else re += std::string("\\") + c;
            }
            const std::regex rx(re);
            std::error_code ec;
            auto consider = [&](const fs::directory_entry& e) {
                if (e.is_regular_file(ec) && std::regex_match(e.path().filename().u8string(), rx)) {
                    found.push_back(e.path().lexically_normal().u8string());
                }
            };
            const fs::path dir = pattern.parent_path();
            if (recurse) {
                for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) consider(*it);
            } else {
                for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) consider(*it);
            }
        }
        std::sort(found.begin(), found.end());
        set_var(args[1], join_list(found));
    } else if (args[0] == "READ" && args.size() >= 3) {
        std::ifstream in(resolve_path(args[1]), std::ios::binary);
        std::stringstream ss;
        ss << in.rdbuf();
        set_var(args[2], ss.str());
    } else if (args[0] == "TO_CMAKE_PATH" && args.size() >= 3) {
        std::string p = args[1];
        std::replace(p.begin(), p.end(), '\\', '/');
        set_var(args[2], p);
    }
}

void Runner::builtin_include(const std::vector<std::string>& args, int line) {
    if (args.empty()) return;
    bool optional = false;
    std::string result_var;
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "OPTIONAL") optional = true;
        if (args[i] == "RESULT_VARIABLE" && i + 1 < args.size()) result_var = args[i + 1];
    }
    const std::string path = resolve_path(args[0]);
    std::error_code ec;
    if (!fs::is_regular_file(fs::u8path(path), ec)) {
        if (!optional) fail("include: нет файла " + path, line);
        if (!result_var.empty()) set_var(result_var, "NOTFOUND");
        return;
    }
    const std::string saved = get("CMAKE_CURRENT_SOURCE_DIR");
    std::string err;
    if (!run_file(path, err) && error.empty()) error = err;
    set_var("CMAKE_CURRENT_SOURCE_DIR", saved);
    if (!result_var.empty()) set_var(result_var, path);
}

void Runner::builtin_subdirectory(const std::vector<std::string>& args, int line) {
    (void)line;
    if (args.empty()) return;
    const std::string dir = resolve_path(args[0]);
    const std::string file = (fs::u8path(dir) / "CMakeLists.txt").u8string();
    std::error_code ec;
    if (!fs::is_regular_file(fs::u8path(file), ec)) return;
    frames_.push_back(Frame{frames_.back().vars});
    set_var("CMAKE_CURRENT_SOURCE_DIR", dir);
    std::string err;
    run_file(file, err);
    frames_.pop_back();
    if (!err.empty() && error.empty()) error = err;
}

void Runner::builtin_parse_arguments(const std::vector<std::string>& args) {
    if (args.size() < 4) return;
    const std::string& prefix = args[0];
    auto words = [](const std::string& s) {
        std::vector<std::string> out;
        std::stringstream ss(s);
        std::string w;
        while (ss >> w) out.push_back(w);
        return out;
    };
    const std::vector<std::string> options = words(args[1]);
    const std::vector<std::string> singles = words(args[2]);
    const std::vector<std::string> multis = words(args[3]);
    const std::vector<std::string> input(args.begin() + 4, args.end());
    auto has = [](const std::vector<std::string>& v, const std::string& w) {
        return std::find(v.begin(), v.end(), w) != v.end();
    };
    for (const std::string& o : options) set_var(prefix + "_" + o, "FALSE");
    for (const std::string& s : singles) set_var(prefix + "_" + s, "");
    for (const std::string& m : multis) set_var(prefix + "_" + m, "");
    std::vector<std::string> unparsed;
    std::string current_multi;
    for (std::size_t i = 0; i < input.size(); ++i) {
        const std::string& w = input[i];
        if (has(options, w)) {
            set_var(prefix + "_" + w, "TRUE");
            current_multi.clear();
        } else if (has(singles, w)) {
            if (i + 1 < input.size()) set_var(prefix + "_" + w, input[++i]);
            current_multi.clear();
        } else if (has(multis, w)) {
            current_multi = w;
        } else if (!current_multi.empty()) {
            const std::string key = prefix + "_" + current_multi;
            const std::string v = get(key);
            set_var(key, v.empty() ? w : v + ";" + w);
        } else {
            unparsed.push_back(w);
        }
    }
    set_var(prefix + "_UNPARSED_ARGUMENTS", join_list(unparsed));
    set_var(prefix + "_KEYWORDS_MISSING_VALUES", "");
}

void Runner::builtin_math(const std::vector<std::string>& args) {
    if (args.size() < 3 || args[0] != "EXPR") return;
    // Integer "a OP b" expressions are enough for the component files.
    std::stringstream ss(args[2]);
    long long a = 0, b = 0;
    std::string op;
    ss >> a >> op >> b;
    long long r = a;
    if (op == "+") r = a + b;
    else if (op == "-") r = a - b;
    else if (op == "*") r = a * b;
    else if (op == "/") r = b ? a / b : 0;
    else if (op == "%") r = b ? a % b : 0;
    else if (op == "<<") r = a << b;
    else if (op == ">>") r = a >> b;
    else if (op == "&") r = a & b;
    else if (op == "|") r = a | b;
    set_var(args[1], std::to_string(r));
}

void Runner::builtin_component(const std::string& name, const std::vector<std::string>& args, int line) {
    (void)line;
    if (!props) return;
    auto& p = *props;
    if (name == "idf_build_get_property" && args.size() >= 2) {
        const auto it = p.find("build:" + args[1]);
        const auto g = session_.globals.find(args[1]);
        if (it != p.end()) set_var(args[0], it->second);
        else set_var(args[0], g == session_.globals.end() ? "" : g->second);
    } else if (name == "idf_build_set_property" && args.size() >= 2) {
        std::string& slot = p["build:" + args[0]];
        const bool append = args.back() == "APPEND";
        std::string value;
        for (std::size_t i = 1; i < args.size() - (append ? 1 : 0); ++i) {
            if (i > 1) value += ';';
            value += args[i];
        }
        slot = append && !slot.empty() ? slot + ";" + value : value;
    } else if (name == "idf_component_get_property" && args.size() >= 3) {
        const auto it = p.find("component:" + args[1] + ":" + args[2]);
        set_var(args[0], it == p.end() ? "" : it->second);
    } else if (name == "set_property" || name == "get_property") {
        // Only the global properties used by the component files.
        if (name == "set_property" && args.size() >= 4 && args[0] == "GLOBAL") {
            const auto pos = std::find(args.begin(), args.end(), "PROPERTY");
            if (pos != args.end() && pos + 1 != args.end()) {
                std::string& slot = p["global:" + *(pos + 1)];
                std::string value;
                for (auto v = pos + 2; v != args.end(); ++v) value += (value.empty() ? "" : ";") + *v;
                slot = std::find(args.begin(), args.end(), "APPEND") != args.end() && !slot.empty() ? slot + ";" + value : value;
            }
        } else if (name == "get_property" && args.size() >= 4) {
            const auto pos = std::find(args.begin(), args.end(), "PROPERTY");
            if (pos != args.end() && pos + 1 != args.end()) {
                const auto it = p.find("global:" + *(pos + 1));
                set_var(args[0], it == p.end() ? "" : it->second);
            }
        }
    } else if (name == "idf_component_register" && component) {
        Component& c = *component;
        enum class Kind { None, Single, Multi } kind = Kind::None;
        std::string single_key;
        std::vector<std::string>* target = nullptr;
        for (const std::string& a : args) {
            if (a == "WHOLE_ARCHIVE") {
                c.whole_archive = true;
                kind = Kind::None;
                target = nullptr;
            } else if (a == "KCONFIG") {
                kind = Kind::Single;
                single_key = a;
                target = nullptr;
            } else if (a == "KCONFIG_PROJBUILD") {
                kind = Kind::Single;
                single_key = a;
                target = nullptr;
            } else if (a == "SDKCONFIG_RENAME") {
                kind = Kind::Single;
                single_key = a;
                target = nullptr;
            } else if (a == "SRCS" || a == "SRC_DIRS" || a == "EXCLUDE_SRCS" || a == "INCLUDE_DIRS" ||
                       a == "PRIV_INCLUDE_DIRS" || a == "LDFRAGMENTS" || a == "REQUIRES" || a == "PRIV_REQUIRES" ||
                       a == "REQUIRED_IDF_TARGETS" || a == "EMBED_FILES" || a == "EMBED_TXTFILES") {
                kind = Kind::Multi;
                single_key.clear();
                target = a == "SRCS" ? &c.srcs
                         : a == "SRC_DIRS" ? &c.src_dirs
                         : a == "EXCLUDE_SRCS" ? &c.exclude_srcs
                         : a == "INCLUDE_DIRS" ? &c.include_dirs
                         : a == "PRIV_INCLUDE_DIRS" ? &c.priv_include_dirs
                         : a == "LDFRAGMENTS" ? &c.ldfragments
                         : a == "REQUIRES" ? &c.requires_public
                         : a == "PRIV_REQUIRES" ? &c.requires_private
                         : nullptr;
                if (!target) kind = Kind::None;
            } else if (kind == Kind::Single) {
                if (single_key == "KCONFIG") c.kconfig = a;
                else if (single_key == "KCONFIG_PROJBUILD") c.kconfig_projbuild = a;
                else if (single_key == "SDKCONFIG_RENAME") c.sdkconfig_rename = a;
                kind = Kind::None;
            } else if (kind == Kind::Multi && target) {
                const bool dirs = target == &c.include_dirs || target == &c.priv_include_dirs;
                const bool fragments = target == &c.ldfragments;
                // idf_component_register() normalises its directories; target_include_directories() does not.
                for (const std::string& piece : split_list(a)) {
                    if (dirs) target->push_back(normal_dir(raw_path(piece)));
                    else if (fragments) target->push_back(fs::u8path(raw_path(piece)).lexically_normal().u8string());
                    else target->push_back(piece);
                }
            }
        }
        c.registered = true;
    } else if (name == "idf_component_optional_requires" && component && !args.empty()) {
        std::vector<std::string>& dst = args[0] == "PRIVATE" ? component->optional_private : component->optional_public;
        dst.insert(dst.end(), args.begin() + 1, args.end());
    }
}

void Runner::builtin_target(const std::string& name, const std::vector<std::string>& raw_args) {
    Component& c = *component;
    // A list passed in one argument ("${srcs}") holds several items. Property values keep their own
    // ';' separators, so set_source_files_properties() gets the arguments unsplit.
    std::vector<std::string> args;
    if (name == "set_source_files_properties" || name == "set_property") {
        args = raw_args;
    } else {
        for (const std::string& a : raw_args) {
            for (const std::string& piece : split_list(a)) args.push_back(piece);
        }
    }
    // Keywords that select the scope of an item list; they are not items.
    auto is_scope = [](const std::string& w) {
        return w == "PRIVATE" || w == "PUBLIC" || w == "INTERFACE" || w == "BEFORE" || w == "SYSTEM";
    };
    auto items_from = [&](std::size_t first, std::vector<std::string>& out) {
        for (std::size_t i = first; i < args.size(); ++i) {
            if (!is_scope(args[i]) && args[i] != "PROCESS") out.push_back(args[i]);
        }
    };
    if (name == "target_sources") {
        if (args.size() >= 2) items_from(1, c.target_sources);
        for (std::string& s : c.target_sources) s = raw_path(s);
    } else if (name == "target_compile_definitions") {
        if (args.size() >= 2) items_from(1, c.definitions);
    } else if (name == "target_compile_options") {
        if (args.size() >= 2) items_from(1, c.compile_options);
    } else if (name == "target_link_options") {
        if (args.size() >= 2) items_from(1, c.link_options);
    } else if (name == "target_link_libraries") {
        if (args.size() >= 2) items_from(1, c.link_libraries);
    } else if (name == "target_include_directories") {
        std::vector<std::string>* dst = &c.public_includes;
        for (std::size_t i = 1; i < args.size(); ++i) {
            const std::string& w = args[i];
            if (w == "PUBLIC" || w == "INTERFACE") dst = &c.public_includes;
            else if (w == "PRIVATE") dst = &c.private_includes;
            else if (w != "SYSTEM" && w != "BEFORE") dst->push_back(raw_path(w));
        }
    } else if (name == "target_linker_script") {
        if (args.size() < 3) return;
        for (std::size_t i = 2; i < args.size() && args[i] != "PROCESS"; ++i) {
            c.linker_scripts.push_back(resolve_path(args[i]));
        }
    } else if (name == "set_source_files_properties" || name == "set_property") {
        // set_property(SOURCE files [APPEND|APPEND_STRING] PROPERTY NAME value) is the same as
        // set_source_files_properties(files PROPERTIES NAME value) for the source files.
        if (name == "set_property" && (args.size() < 2 || args[0] != "SOURCE")) return;
        Component::SourceProperty sp;
        std::size_t i = name == "set_property" ? 1 : 0;
        for (; i < args.size() && args[i] != "PROPERTIES" && args[i] != "PROPERTY"; ++i) {
            if (args[i] != "SOURCE" && args[i] != "APPEND" && args[i] != "APPEND_STRING") sp.files.push_back(args[i]);
        }
        ++i;  // the PROPERTIES or PROPERTY keyword
        // The property pairs: NAME VALUE, the last pair wins for each name.
        for (std::size_t j = i; j + 1 < args.size(); j += 2) {
            sp.name = args[j];
            sp.value = args[j + 1];
            c.source_properties.push_back(sp);
        }
    } else if (name == "idf_define_esp_err_codes") {
        // The function does nothing unless the error-name lookup is enabled.
        const auto on = session_.globals.find("CONFIG_ESP_ERR_TO_NAME_LOOKUP");
        if (on == session_.globals.end() || on->second != "y") return;
        bool headers = false;
        for (const std::string& w : args) {
            if (w == "HEADERS") headers = true;
            else if (headers) c.esp_err_headers.push_back(raw_path(w));
        }
    } else if (name == "add_prebuilt_library") {
        if (args.size() < 2) return;
        Component::Prebuilt pb;
        pb.name = args[0];
        pb.path = resolve_path(args[1]);
        for (std::size_t i = 2; i < args.size(); ++i) {
            if (args[i] == "REQUIRES" || args[i] == "PRIV_REQUIRES") continue;
            pb.needs.push_back(args[i]);
        }
        c.prebuilt.push_back(pb);
    } else if (name == "target_add_binary_data") {
        if (args.size() >= 2) c.embed_files.push_back(resolve_path(args[1]));
    }
}

bool Session::component(const std::string& dir, Component& out, std::string& error) {
    out = Component{};
    out.dir = fs::u8path(dir).lexically_normal().u8string();
    out.name = fs::u8path(dir).filename().u8string();
    std::map<std::string, std::string> vars = globals;
    vars["CMAKE_CURRENT_SOURCE_DIR"] = out.dir;
    vars["IDF_PATH"] = idf_root;
    vars["COMPONENT_DIR"] = out.dir;
    vars["COMPONENT_NAME"] = out.name;
    vars["COMPONENT_LIB"] = out.name;
    vars["COMPONENT_TARGET"] = out.name;
    if (!full_build) vars["CMAKE_BUILD_EARLY_EXPANSION"] = "1";
    Runner runner(*this, vars);
    runner.component = &out;
    runner.props = &props;
    runner.skipped = &skipped;
    return runner.run_file((fs::u8path(out.dir) / "CMakeLists.txt").u8string(), error);
}

bool load_config(const std::string& path, std::map<std::string, std::string>& values, std::string& error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "не открыт " + path;
        return false;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    std::vector<Command> cmds;
    Parser parser(ss.str());
    if (!parser.parse(cmds, error)) {
        error = path + ": " + error;
        return false;
    }
    for (const Command& cmd : cmds) {
        if (lower(cmd.name) != "set" || cmd.args.empty()) continue;
        std::string value;
        for (std::size_t i = 1; i < cmd.args.size(); ++i) {
            if (i > 1) value += ';';
            value += unprotect(cmd.args[i].text);
        }
        values[cmd.args[0].text] = value;
    }
    return true;
}

} // namespace cmake
