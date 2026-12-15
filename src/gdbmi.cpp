#include "gdbmi.hpp"

#include <cctype>
#include <cstdio>

namespace gdbmi {

const Value* Value::find(const std::string& key) const {
    for (const auto& f : fields) {
        if (f.first == key) return &f.second;
    }
    return nullptr;
}

std::string Value::str(const std::string& key) const {
    const Value* v = find(key);
    return v && v->kind == Kind::String ? v->text : std::string();
}

namespace {

class Cursor {
public:
    explicit Cursor(const std::string& s) : s_(s) {}

    bool done() const { return pos_ >= s_.size(); }
    char peek() const { return done() ? '\0' : s_[pos_]; }
    void skip() { ++pos_; }
    bool eat(char c) {
        if (peek() != c) return false;
        ++pos_;
        return true;
    }

    // Name of a result: letters, digits, '-' and '_'.
    std::string name() {
        std::string out;
        while (!done() && (std::isalnum(static_cast<unsigned char>(peek())) || peek() == '-' || peek() == '_')) {
            out += peek();
            ++pos_;
        }
        return out;
    }

    bool string(std::string& out) {
        if (!eat('"')) return false;
        out.clear();
        while (!done() && peek() != '"') {
            char c = s_[pos_++];
            if (c != '\\') {
                out += c;
                continue;
            }
            if (done()) return false;
            c = s_[pos_++];
            switch (c) {
            case 'n': out += '\n'; break;
            case 't': out += '\t'; break;
            case 'r': out += '\r'; break;
            case 'a': out += '\a'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'v': out += '\v'; break;
            case '"': out += '"'; break;
            case '\\': out += '\\'; break;
            default:
                if (c >= '0' && c <= '7') {
                    int code = c - '0';
                    for (int i = 0; i < 2 && !done() && peek() >= '0' && peek() <= '7'; ++i) {
                        code = code * 8 + (s_[pos_++] - '0');
                    }
                    out += static_cast<char>(code);
                } else {
                    out += c;
                }
            }
        }
        return eat('"');
    }

    bool value(Value& out) {
        if (peek() == '"') {
            out.kind = Value::Kind::String;
            return string(out.text);
        }
        if (eat('{')) {
            out.kind = Value::Kind::Tuple;
            out.fields.clear();
            while (!done() && peek() != '}') {
                std::string key = name();
                if (key.empty() || !eat('=')) return false;
                Value v;
                if (!value(v)) return false;
                out.fields.emplace_back(std::move(key), std::move(v));
                if (!eat(',')) break;
            }
            return eat('}');
        }
        if (eat('[')) {
            out.kind = Value::Kind::List;
            out.fields.clear();
            while (!done() && peek() != ']') {
                std::string key;
                const std::size_t mark = pos_;
                std::string word = name();
                if (!word.empty() && eat('=')) {
                    key = std::move(word);
                } else {
                    pos_ = mark;
                }
                Value v;
                if (!value(v)) return false;
                out.fields.emplace_back(std::move(key), std::move(v));
                if (!eat(',')) break;
            }
            return eat(']');
        }
        return false;
    }

    // "name=value,name=value..." after a class; the results form a tuple.
    bool results(Value& out) {
        out.kind = Value::Kind::Tuple;
        out.fields.clear();
        while (eat(',')) {
            std::string key = name();
            if (key.empty() || !eat('=')) return false;
            Value v;
            if (!value(v)) return false;
            out.fields.emplace_back(std::move(key), std::move(v));
        }
        return done();
    }

private:
    const std::string& s_;
    std::size_t pos_ = 0;
};

Record unknown(const std::string& line) {
    Record r;
    r.kind = Record::Kind::Unknown;
    r.text = line;
    return r;
}

std::string trim_cr(const std::string& line) {
    std::string out = line;
    while (!out.empty() && (out.back() == '\r' || out.back() == '\n' || out.back() == ' ')) out.pop_back();
    return out;
}

} // namespace

Record parse(const std::string& raw) {
    const std::string line = trim_cr(raw);
    if (line == "(gdb)") {
        Record r;
        r.kind = Record::Kind::Prompt;
        return r;
    }

    Cursor c(line);
    Record r;
    while (!c.done() && std::isdigit(static_cast<unsigned char>(c.peek()))) {
        r.token = r.token * 10 + static_cast<std::uint64_t>(c.peek() - '0');
        c.skip();
    }
    const char prefix = c.peek();
    switch (prefix) {
    case '^': r.kind = Record::Kind::Result; break;
    case '*': r.kind = Record::Kind::Exec; break;
    case '+': r.kind = Record::Kind::Status; break;
    case '=': r.kind = Record::Kind::Notify; break;
    case '~': r.kind = Record::Kind::Console; break;
    case '@': r.kind = Record::Kind::Target; break;
    case '&': r.kind = Record::Kind::Log; break;
    default: return unknown(line);
    }
    c.skip();

    if (r.kind == Record::Kind::Console || r.kind == Record::Kind::Target || r.kind == Record::Kind::Log) {
        std::string text;
        if (!c.string(text) || !c.done()) return unknown(line);
        r.text = std::move(text);
        return r;
    }

    std::string cls;
    while (!c.done() && c.peek() != ',') {
        cls += c.peek();
        c.skip();
    }
    if (cls.empty()) return unknown(line);
    r.cls = std::move(cls);
    if (!c.results(r.data)) return unknown(line);
    return r;
}

std::string format(std::uint64_t token, const std::string& command) {
    return std::to_string(token) + command;
}

std::string quote(const std::string& text) {
    std::string out = "\"";
    for (char c : text) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\t': out += "\\t"; break;
        case '\r': out += "\\r"; break;
        default: out += c;
        }
    }
    return out + "\"";
}

std::vector<std::uint8_t> hex_bytes(const std::string& hex) {
    std::vector<std::uint8_t> out;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
        unsigned int v = 0;
        if (std::sscanf(hex.substr(i, 2).c_str(), "%2x", &v) != 1) break;
        out.push_back(static_cast<std::uint8_t>(v));
    }
    return out;
}

} // namespace gdbmi
