#pragma once
#include <cctype>
#include <string>

namespace search {
// ASCII and Russian case pairs preserve byte lengths, so matches map directly
// back to the UTF-8 byte positions used by the editor.
inline std::string fold(std::string s) {
    for (size_t i = 0; i < s.size(); ++i) {
        const auto c = static_cast<unsigned char>(s[i]);
        if (c >= 'A' && c <= 'Z') s[i] += 'a' - 'A';
        if (c != 0xd0 || i + 1 == s.size()) continue;
        const auto next = static_cast<unsigned char>(s[i + 1]);
        if (next == 0x81) {
            s[i] = char(0xd1);
            s[i + 1] = char(0x91);
        } else if (next >= 0x90 && next <= 0x9f)
            s[i + 1] = char(next + 32);
        else if (next >= 0xa0 && next <= 0xaf) {
            s[i] = char(0xd1);
            s[i + 1] = char(next - 32);
        }
    }
    return s;
}

inline bool word_byte(unsigned char c) { return c >= 128 || c == '_' || std::isalnum(c); }
inline bool boundary(const std::string& text, size_t at, size_t n) {
    return (!at || !word_byte(text[at - 1])) && (at + n == text.size() || !word_byte(text[at + n]));
}

// Both arguments must use the same case folding. An empty query never matches.
inline size_t locate(const std::string& text, const std::string& needle, size_t start, bool whole,
                     bool backwards = false) {
    if (needle.empty()) return std::string::npos;
    for (;;) {
        const auto hit = backwards ? text.rfind(needle, start) : text.find(needle, start);
        if (hit == std::string::npos || !whole || boundary(text, hit, needle.size())) return hit;
        if (backwards && hit == 0) return std::string::npos;
        start = backwards ? hit - 1 : hit + 1;
    }
}

inline int replace(std::string& text, const std::string& query, const std::string& replacement,
                   bool match_case, bool whole) {
    const auto needle = match_case ? query : fold(query);
    const auto hay = match_case ? text : fold(text);
    std::string out;
    size_t start = 0;
    int count = 0;
    for (;;) {
        const auto pos = locate(hay, needle, start, whole);
        if (pos == std::string::npos) break;
        out.append(text, start, pos - start);
        out += replacement;
        start = pos + needle.size();
        ++count;
    }
    if (count) {
        out.append(text, start);
        text.swap(out);
    }
    return count;
}
} // namespace search
