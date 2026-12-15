#include "json.hpp"

#include <cstdlib>

namespace json {

const Value* Value::find(const std::string& key) const {
    for (std::size_t i = 0; i < keys.size(); ++i) {
        if (keys[i] == key) return &items[i];
    }
    return nullptr;
}

std::string Value::text(const std::string& key, const std::string& fallback) const {
    const Value* v = find(key);
    return v && v->type == Type::String ? v->string : fallback;
}

std::vector<std::string> Value::list(const std::string& key) const {
    std::vector<std::string> out;
    const Value* v = find(key);
    if (!v || v->type != Type::Array) return out;
    for (const Value& item : v->items) {
        if (item.type == Type::String) out.push_back(item.string);
    }
    return out;
}

namespace {

void append_utf8(std::string& out, unsigned cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

struct Parser {
    const std::string& s;
    std::size_t i = 0;
    std::string error;

    bool fail(const std::string& what) {
        if (error.empty()) error = what + " (позиция " + std::to_string(i) + ")";
        return false;
    }

    void skip_ws() {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i;
    }

    bool literal(const char* word) {
        const std::string w = word;
        if (s.compare(i, w.size(), w) != 0) return false;
        i += w.size();
        return true;
    }

    bool string_body(std::string& out) {
        // The opening quote is already consumed.
        while (i < s.size()) {
            const char c = s[i++];
            if (c == '"') return true;
            if (c != '\\') {
                out += c;
                continue;
            }
            if (i >= s.size()) break;
            const char e = s[i++];
            switch (e) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    if (i + 4 > s.size()) return fail("обрыв \\u");
                    const unsigned cp = static_cast<unsigned>(std::strtoul(s.substr(i, 4).c_str(), nullptr, 16));
                    i += 4;
                    append_utf8(out, cp);
                    break;
                }
                default: return fail("неизвестная escape-последовательность");
            }
        }
        return fail("незакрытая строка");
    }

    bool value(Value& v, int depth) {
        if (depth > 64) return fail("слишком глубокая вложенность");
        skip_ws();
        if (i >= s.size()) return fail("неожиданный конец");
        const char c = s[i];
        if (c == '{') {
            ++i;
            v.type = Value::Type::Object;
            skip_ws();
            if (i < s.size() && s[i] == '}') { ++i; return true; }
            while (true) {
                skip_ws();
                if (i >= s.size() || s[i] != '"') return fail("ожидался ключ");
                ++i;
                std::string key;
                if (!string_body(key)) return false;
                skip_ws();
                if (i >= s.size() || s[i] != ':') return fail("ожидалось ':'");
                ++i;
                Value child;
                if (!value(child, depth + 1)) return false;
                v.keys.push_back(key);
                v.items.push_back(child);
                skip_ws();
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == '}') { ++i; return true; }
                return fail("ожидалось ',' или '}'");
            }
        }
        if (c == '[') {
            ++i;
            v.type = Value::Type::Array;
            skip_ws();
            if (i < s.size() && s[i] == ']') { ++i; return true; }
            while (true) {
                Value child;
                if (!value(child, depth + 1)) return false;
                v.items.push_back(child);
                skip_ws();
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == ']') { ++i; return true; }
                return fail("ожидалось ',' или ']'");
            }
        }
        if (c == '"') {
            ++i;
            v.type = Value::Type::String;
            return string_body(v.string);
        }
        if (literal("true")) { v.type = Value::Type::Bool; v.boolean = true; return true; }
        if (literal("false")) { v.type = Value::Type::Bool; v.boolean = false; return true; }
        if (literal("null")) { v.type = Value::Type::Null; return true; }
        if (c == '-' || (c >= '0' && c <= '9')) {
            char* end = nullptr;
            v.number = std::strtod(s.c_str() + i, &end);
            const std::size_t used = static_cast<std::size_t>(end - (s.c_str() + i));
            if (used == 0) return fail("некорректное число");
            i += used;
            v.type = Value::Type::Number;
            return true;
        }
        return fail("неожиданный символ");
    }
};

} // namespace

bool parse(const std::string& text, Value& out, std::string& error) {
    Parser p{text, 0, std::string()};
    Value root;
    if (!p.value(root, 0)) {
        error = p.error;
        return false;
    }
    p.skip_ws();
    if (p.i != text.size()) {
        error = "лишние символы после JSON";
        return false;
    }
    out = root;
    return true;
}

} // namespace json
