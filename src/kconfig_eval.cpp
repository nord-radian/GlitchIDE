#include "kconfig_eval.hpp"

#include <optional>
#include <sstream>

#include <cctype>
#include <cstdlib>
#include <map>

namespace kconfig {

namespace {

// Tristate: 0 = n, 1 = m, 2 = y.
int tri_of_text(const std::string& v) {
    if (v == "y") return 2;
    if (v == "m") return 1;
    return 0;
}

const char* text_of_tri(int t) {
    return t == 2 ? "y" : (t == 1 ? "m" : "n");
}

long long number_of(const std::string& v) {
    return std::strtoll(v.c_str(), nullptr, 0);
}

class Evaluator {
public:
    Evaluator(const Database& db, const std::vector<std::pair<std::string, std::string>>& env,
              const std::map<std::string, std::string>& user = {})
        : db_(db), env_(env) {
        for (std::size_t i = 0; i < db.symbols.size(); ++i) index_[db.symbols[i].name] = i;
        user_.resize(db.symbols.size());
        for (const auto& [name, value] : user) {
            const auto it = index_.find(name);
            if (it != index_.end()) user_[it->second] = value;
        }
        defaults_.resize(db.symbols.size());
        for (std::size_t i = 0; i < db.symbols.size(); ++i) defaults_[i] = db.symbols[i].defaults;
        for (const Assignment& a : db.assignments) {
            const auto it = index_.find(a.symbol);
            if (it != index_.end()) defaults_[it->second].push_back(Clause{a.value, a.cond});
        }
        for (const Symbol& s : db.symbols) {
            Sym sym;
            sym.type = s.type;
            sym.value = initial(s.type);
            syms_.push_back(sym);
        }
    }

    bool run(std::string& error);
    std::vector<std::string> result() const;

    void set_values(const std::vector<std::string>& values) {
        for (std::size_t i = 0; i < values.size() && i < syms_.size(); ++i) syms_[i].value = values[i];
    }

private:
    struct Sym {
        Type type = Type::Unknown;
        std::string value;
    };

    const Database& db_;
    const std::vector<std::pair<std::string, std::string>>& env_;
    std::map<std::string, std::size_t> index_;
    std::vector<bool> written;
    std::vector<std::vector<Clause>> defaults_;  // own defaults, then `set default` assignments
    std::vector<Sym> syms_;
    std::vector<std::optional<std::string>> user_;  // values from sdkconfig / sdkconfig.defaults

    // Visibility of a symbol with a prompt: its dependencies and the condition of the prompt. 0 without a prompt.
    int visibility(const Symbol& s, int dep) const {
        if (s.prompt.empty()) return 0;
        int v = dep;
        if (!s.prompt_cond.empty()) {
            const int pc = expr_tri(s.prompt_cond);
            v = v < pc ? v : pc;
        }
        return v;
    }

    bool visible(const Symbol& s, int dep) const { return visibility(s, dep) > 0; }

    // A user value of an int or hex symbol must lie in the ranges that are active; without active ranges any value fits.
    bool in_range(const Symbol& s, const std::string& value) const {
        if (s.type != Type::Int && s.type != Type::Hex) return true;
        const long long v = number_of(value);
        bool any = false;
        bool ok = false;
        for (const std::string& r : s.ranges) {
            std::istringstream in(r);
            std::string low, high, word, cond;
            in >> low >> high;
            in >> word;
            if (word == "if") {
                std::getline(in, cond);
                const std::size_t b = cond.find_first_not_of(" \t");
                cond = b == std::string::npos ? "" : cond.substr(b);
            }
            if (!cond.empty() && expr_tri(cond) == 0) continue;
            any = true;
            if (v >= number_of(value_of(low)) && v <= number_of(value_of(high))) ok = true;
        }
        return !any || ok;
    }

    // Tristate of a bool default: a quoted text is taken as it is written, other text as an expression.
    int tri_of_default(const std::string& e) const {
        std::size_t b = 0;
        while (b < e.size() && std::isspace(static_cast<unsigned char>(e[b]))) ++b;
        if (b == e.size()) return 0;  // an empty value, e.g. an environment variable set to nothing
        if (b < e.size() && (e[b] == '"' || e[b] == '\'')) {
            const std::size_t close = e.find(e[b], b + 1);
            if (close != std::string::npos) return tri_of_text(e.substr(b + 1, close - b - 1));
        }
        return expr_tri(e);
    }

    // The member a choice selects: its first default that is visible, else the first visible member.
    std::string choice_selection(std::size_t c) const {
        std::string user_choice;
        for (std::size_t i = 0; i < db_.symbols.size(); ++i) {
            const Symbol& m = db_.symbols[i];
            if (m.choice == static_cast<int>(c) && user_[i] && *user_[i] == "y" && expr_tri(m.depends) > 0) user_choice = m.name;
        }
        if (!user_choice.empty()) return user_choice;
        for (const Clause& d : db_.choices[c].defaults) {
            if (!d.cond.empty() && expr_tri(d.cond) == 0) continue;
            const auto it = index_.find(d.expr);
            if (it != index_.end() && db_.symbols[it->second].choice == static_cast<int>(c)
                && expr_tri(db_.symbols[it->second].depends) > 0) {
                return d.expr;
            }
        }
        for (const Symbol& m : db_.symbols) {
            if (m.choice == static_cast<int>(c) && expr_tri(m.depends) > 0) return m.name;
        }
        return "";
    }

    static std::string initial(Type t) {
        return (t == Type::Bool || t == Type::Tristate) ? "n" : "";
    }

    // Value of a name in an expression: a symbol, or a literal when no symbol has that name.
    std::string value_of(const std::string& name) const {
        if (name == "y" || name == "n" || name == "m") return name;
        const auto it = index_.find(name);
        if (it != index_.end()) return syms_[it->second].value;
        return name;
    }

    static bool is_tri_sym(const Sym* s) {
        return s && (s->type == Type::Bool || s->type == Type::Tristate);
    }

    // Tristate of an expression operand. Non-bool operands are true when they are not empty or zero.
    int tri_operand(const std::string& name) const {
        if (name == "y") return 2;
        if (name == "m") return 1;
        if (name == "n") return 0;
        const auto it = index_.find(name);
        if (it != index_.end() && is_tri_sym(&syms_[it->second])) return tri_of_text(syms_[it->second].value);
        // A name that is not a symbol is a constant: only y and m are true.
        if (it == index_.end()) return 0;
        const std::string v = syms_[it->second].value;
        if (v.empty() || v == "n" || v == "0") return 0;
        return 2;
    }

    // Expression evaluation over the textual form; `pos` advances through `text`.
    struct Parse {
        const std::string& text;
        std::size_t pos = 0;
    };

    void skip(Parse& p) const {
        while (p.pos < p.text.size() && std::isspace(static_cast<unsigned char>(p.text[p.pos]))) ++p.pos;
    }

    bool peek(Parse& p, const char* op) const {
        skip(p);
        const std::size_t n = std::char_traits<char>::length(op);
        return p.text.compare(p.pos, n, op) == 0;
    }

    bool take(Parse& p, const char* op) const {
        if (!peek(p, op)) return false;
        skip(p);
        p.pos += std::char_traits<char>::length(op);
        return true;
    }

    // An atom: a name, a number, a quoted string, or a parenthesised expression.
    std::string atom(Parse& p, bool& is_tri_ctx, int& tri) const {
        skip(p);
        if (p.pos >= p.text.size()) {
            tri = 0;
            return "";
        }
        if (p.text[p.pos] == '(') {
            ++p.pos;
            tri = expr_or(p);
            is_tri_ctx = true;
            take(p, ")");
            return "";
        }
        if (p.text[p.pos] == '"' || p.text[p.pos] == '\'') {
            const char q = p.text[p.pos++];
            std::string out;
            while (p.pos < p.text.size() && p.text[p.pos] != q) out += p.text[p.pos++];
            if (p.pos < p.text.size()) ++p.pos;
            is_tri_ctx = false;
            return out;
        }
        std::size_t end = p.pos;
        while (end < p.text.size() && (std::isalnum(static_cast<unsigned char>(p.text[end])) || p.text[end] == '_')) ++end;
        if (end == p.pos) {
            ++p.pos;  // unknown character: skip it
            tri = 0;
            return "";
        }
        const std::string name = p.text.substr(p.pos, end - p.pos);
        p.pos = end;
        is_tri_ctx = true;
        tri = tri_operand(name);
        return value_of(name);
    }

    // Comparison: operands compare as numbers when both are numbers, otherwise as text.
    int comparison(Parse& p) const {
        bool tri_ctx = false;
        int tri = 0;
        const std::string a = atom(p, tri_ctx, tri);
        const char* ops[] = {"!=", "=", "<=", ">=", "<", ">"};
        for (const char* op : ops) {
            if (!take(p, op)) continue;
            bool tri_ctx_b = false;
            int tri_b = 0;
            const std::string b = atom(p, tri_ctx_b, tri_b);
            const bool numeric = !a.empty() && !b.empty()
                && (std::isdigit(static_cast<unsigned char>(a[0])) || a[0] == '-')
                && (std::isdigit(static_cast<unsigned char>(b[0])) || b[0] == '-');
            const long long x = number_of(a), y = number_of(b);
            const std::string op_name = op;
            bool result = false;
            if (op_name == "=") result = numeric ? x == y : a == b;
            else if (op_name == "!=") result = numeric ? x != y : a != b;
            else if (op_name == "<") result = numeric ? x < y : a < b;
            else if (op_name == ">") result = numeric ? x > y : a > b;
            else if (op_name == "<=") result = numeric ? x <= y : a <= b;
            else result = numeric ? x >= y : a >= b;
            return result ? 2 : 0;
        }
        return tri;
    }

    int and_expr(Parse& p) const {
        int v = comparison_or_unary(p);
        while (take(p, "&&")) {
            const int r = comparison_or_unary(p);
            v = v < r ? v : r;
        }
        return v;
    }

    int or_expr_inner(Parse& p) const {
        int v = and_expr(p);
        while (take(p, "||")) {
            const int r = and_expr(p);
            v = v > r ? v : r;
        }
        return v;
    }

    int comparison_or_unary(Parse& p) const {
        if (take(p, "!")) return 2 - comparison_or_unary(p);
        return comparison(p);
    }

public:
    std::vector<bool> written_flags() const { return written; }

    // Tristate value of a Kconfig expression.
    int expr_tri(const std::string& text) const {
        if (text.empty()) return 2;
        Parse p{text, 0};
        return expr_or(p);
    }

    // A default or select value: the text of the expression when it is a plain value, else its tristate.
    std::string expr_value(const std::string& raw) const {
        const std::string text = expand_macros(raw);
        std::string t = text;
        while (!t.empty() && std::isspace(static_cast<unsigned char>(t.back()))) t.pop_back();
        std::size_t start = 0;
        while (start < t.size() && std::isspace(static_cast<unsigned char>(t[start]))) ++start;
        t = t.substr(start);
        if (t.size() >= 2 && (t[0] == '"' || t[0] == '\'') && t.back() == t[0]) return t.substr(1, t.size() - 2);
        bool plain = !t.empty();
        for (char c : t) {
            if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.' || c == '-')) plain = false;
        }
        if (plain) return value_of(t);
        return text_of_tri(expr_tri(text));
    }

    int expr_or(Parse& p) const { return or_expr_inner(p); }

    // $NAME and $(NAME) take the value of the environment variable, empty when it is not set.
    std::string expand_macros(const std::string& text) const {
        std::string out;
        for (std::size_t i = 0; i < text.size(); ++i) {
            if (text[i] != '$' || i + 1 >= text.size()) {
                out += text[i];
                continue;
            }
            std::string name;
            std::size_t end = i;
            if (text[i + 1] == '(') {
                const std::size_t close = text.find(')', i + 2);
                if (close == std::string::npos) {
                    out += text[i];
                    continue;
                }
                name = text.substr(i + 2, close - i - 2);
                end = close;
            } else {
                std::size_t j = i + 1;
                while (j < text.size() && (std::isalnum(static_cast<unsigned char>(text[j])) || text[j] == '_')) ++j;
                name = text.substr(i + 1, j - i - 1);
                end = j - 1;
            }
            // An unset variable stays as written, as kconfiglib does.
            bool found = false;
            for (const auto& kv : env_) {
                if (kv.first == name) {
                    out += kv.second;
                    found = true;
                }
            }
            if (!found) out += text.substr(i, end - i + 1);
            i = end;
        }
        return out;
    }
};

bool Evaluator::run(std::string& error) {
    (void)error;
    bool changed = true;
    for (int pass = 0; changed && pass < 200; ++pass) {
        changed = false;
        written.assign(db_.symbols.size(), false);
        std::vector<std::string> selected(db_.choices.size());
        for (std::size_t c = 0; c < db_.choices.size(); ++c) selected[c] = choice_selection(c);
        for (std::size_t i = 0; i < db_.symbols.size(); ++i) {
            const Symbol& s = db_.symbols[i];
            Sym& sym = syms_[i];
            std::string next;
            const int dep = expr_tri(s.depends);
            if (s.choice >= 0) {
                const std::size_t c = static_cast<std::size_t>(s.choice);
                const bool on = selected[c] == s.name && dep > 0 && expr_tri(db_.choices[c].depends) > 0;
                const std::string v = on ? "y" : "n";
                written[i] = visible(s, dep) && expr_tri(db_.choices[c].depends) > 0;
                if (sym.value != v) {
                    sym.value = v;
                    changed = true;
                }
                continue;
            }
            if (sym.type == Type::Bool || sym.type == Type::Tristate) {
                // kconfiglib's bool rules: a visible symbol is written; a default counts only when it is not n.
                const int vis = visibility(s, dep);
                int value = 0;
                bool wr = vis > 0;
                if (user_[i] && vis > 0) {
                    value = tri_of_text(*user_[i]) < vis ? tri_of_text(*user_[i]) : vis;
                } else {
                    for (const Clause& d : defaults_[i]) {
                        if (!d.cond.empty() && expr_tri(d.cond) == 0) continue;
                        value = tri_of_default(d.expr);
                        if (sym.type == Type::Bool && value > 0) value = 2;
                        value = value < dep ? value : dep;
                        if (value > 0) wr = true;
                        break;
                    }
                }
                int forced = 0;
                for (const Symbol& other : db_.symbols) {
                    for (const Clause& sel : other.selects) {
                        if (sel.expr != s.name) continue;
                        const std::size_t oi = index_.at(other.name);
                        const int ov = tri_of_text(syms_[oi].value);
                        if (!sel.cond.empty() && expr_tri(sel.cond) == 0) continue;
                        if (ov > forced) forced = ov;
                    }
                }
                if (forced > 0) wr = true;
                if (forced > value) value = forced;
                next = text_of_tri(value);
                written[i] = wr;
            } else {
                next = "";
                if (dep == 0) {
                    if (sym.value != next) {
                        sym.value = next;
                        changed = true;
                    }
                    continue;
                }
                written[i] = visible(s, dep);
                if (user_[i] && visible(s, dep) && in_range(s, *user_[i])) {
                    next = *user_[i];
                    written[i] = true;
                } else {
                    for (const Clause& d : defaults_[i]) {
                        if (!d.cond.empty() && expr_tri(d.cond) == 0) continue;
                        next = expr_value(d.expr);
                        written[i] = true;
                        break;
                    }
                }
            }
            if (next != sym.value) {
                sym.value = next;
                changed = true;
            }
        }
    }
    return true;
}

std::vector<std::string> Evaluator::result() const {
    std::vector<std::string> out;
    for (const Sym& s : syms_) out.push_back(s.value);
    return out;
}

} // namespace

int evaluate_expression(const Database& db, const Values& values, const std::string& expression) {
    static const std::vector<std::pair<std::string, std::string>> no_env;
    Evaluator ev(db, no_env);
    ev.set_values(values.values);
    return ev.expr_tri(expression);
}

bool evaluate(const Database& db, const std::vector<std::pair<std::string, std::string>>& env, Values& out,
              std::string& error, const std::map<std::string, std::string>& user) {
    Evaluator ev(db, env, user);
    if (!ev.run(error)) return false;
    out.names.clear();
    for (const Symbol& s : db.symbols) out.names.push_back(s.name);
    out.values = ev.result();
    out.written = ev.written_flags();
    return true;
}

} // namespace kconfig
