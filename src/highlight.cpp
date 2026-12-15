#include "highlight.hpp"

#include <cctype>
#include <cstring>

namespace code {

namespace {

const char* const kKeywords[] = {
    // C
    "auto", "break", "case", "const", "continue", "default", "do", "else", "enum", "extern",
    "for", "goto", "if", "inline", "register", "restrict", "return", "sizeof", "static",
    "struct", "switch", "typedef", "union", "volatile", "while", "asm", "__asm",
    // C++
    "class", "namespace", "template", "typename", "public", "private", "protected", "virtual",
    "override", "final", "new", "delete", "this", "nullptr", "using", "try", "catch", "throw",
    "noexcept", "constexpr", "consteval", "constinit", "explicit", "friend", "operator",
    "static_cast", "dynamic_cast", "reinterpret_cast", "const_cast", "decltype", "alignas",
    "alignof", "concept", "requires", "co_await", "co_return", "co_yield", "mutable",
    "thread_local", "static_assert", "typeid", "export", "module", "import",
    // C++ alternative tokens
    "and", "or", "not", "xor", "bitand", "bitor", "compl", "and_eq", "or_eq", "not_eq", "xor_eq",
};

const char* const kTypes[] = {
    "void", "char", "short", "int", "long", "float", "double", "signed", "unsigned", "bool",
    "wchar_t", "char8_t", "char16_t", "char32_t",
    "uint8_t", "uint16_t", "uint32_t", "uint64_t", "int8_t", "int16_t", "int32_t", "int64_t",
    "intptr_t", "uintptr_t", "nullptr_t", "size_t", "ssize_t", "ptrdiff_t", "NULL", "true", "false",
    // Common standard library names, so that std::string and friends are coloured.
    "std", "string", "string_view", "vector", "array", "map", "unordered_map", "set", "pair",
    "optional", "unique_ptr", "shared_ptr", "weak_ptr", "function", "thread", "mutex",
};

bool in_list(const std::string& word, const char* const* list, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) {
        if (word == list[i]) return true;
    }
    return false;
}

bool ident_start(char c) { return std::isalpha(static_cast<unsigned char>(c)) || c == '_'; }
bool ident_char(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

} // namespace

std::vector<bool> comment_states(const std::vector<std::string>& lines) {
    std::vector<bool> out(lines.size(), false);
    bool open = false;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        out[i] = open;
        const std::string& s = lines[i];
        bool in_str = false;
        for (std::size_t j = 0; j < s.size(); ++j) {
            if (open) {
                if (s[j] == '*' && j + 1 < s.size() && s[j + 1] == '/') {
                    open = false;
                    ++j;
                }
                continue;
            }
            if (in_str) {
                if (s[j] == '\\') ++j;
                else if (s[j] == '"') in_str = false;
                continue;
            }
            if (s[j] == '"') in_str = true;
            else if (s[j] == '\'') {
                for (++j; j < s.size() && s[j] != '\''; ++j) {
                    if (s[j] == '\\') ++j;
                }
            } else if (s[j] == '/' && j + 1 < s.size() && s[j + 1] == '/') break;
            else if (s[j] == '/' && j + 1 < s.size() && s[j + 1] == '*') {
                open = true;
                ++j;
            }
        }
    }
    return out;
}

std::vector<Span> highlight_line(const std::string& s, bool in_comment) {
    std::vector<Span> spans;
    const std::size_t n = s.size();
    std::size_t i = 0;

    std::size_t first = 0;
    while (first < n && (s[first] == ' ' || s[first] == '\t')) ++first;
    const bool preproc = first < n && s[first] == '#';

    auto push = [&](std::size_t b, std::size_t e, Tok k) {
        if (e > b) spans.push_back(Span{static_cast<int>(b), static_cast<int>(e), k});
    };

    if (in_comment) {
        std::size_t end = s.find("*/");
        end = end == std::string::npos ? n : end + 2;
        push(0, end, Tok::Comment);
        i = end;
    }

    while (i < n) {
        const char c = s[i];
        if (c == '/' && i + 1 < n && s[i + 1] == '/') {
            push(i, n, Tok::Comment);
            break;
        }
        if (c == '/' && i + 1 < n && s[i + 1] == '*') {
            std::size_t end = s.find("*/", i + 2);
            end = end == std::string::npos ? n : end + 2;
            push(i, end, Tok::Comment);
            i = end;
            continue;
        }
        if (c == '"' || c == '\'') {
            std::size_t j = i + 1;
            while (j < n && s[j] != c) {
                if (s[j] == '\\') ++j;
                ++j;
            }
            j = j < n ? j + 1 : n;
            push(i, j, Tok::String);
            i = j;
            continue;
        }
        if (std::isdigit(static_cast<unsigned char>(c))) {
            std::size_t j = i;
            while (j < n && (ident_char(s[j]) || s[j] == '.')) ++j;
            push(i, j, Tok::Number);
            i = j;
            continue;
        }
        if (ident_start(c)) {
            std::size_t j = i;
            while (j < n && ident_char(s[j])) ++j;
            const std::string word = s.substr(i, j - i);
            Tok kind = Tok::Plain;
            if (in_list(word, kKeywords, sizeof(kKeywords) / sizeof(kKeywords[0]))) kind = Tok::Keyword;
            else if (in_list(word, kTypes, sizeof(kTypes) / sizeof(kTypes[0]))) kind = Tok::Type;
            push(i, j, kind);
            i = j;
            continue;
        }
        ++i;
    }

    if (preproc) {
        for (auto& sp : spans) {
            if (sp.kind == Tok::Plain || sp.kind == Tok::Keyword || sp.kind == Tok::Type) {
                sp.kind = Tok::Preproc;
            }
        }
    }
    return spans;
}

} // namespace code
