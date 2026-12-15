#include "esp_efuse.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <stdexcept>
#include <vector>

namespace esp::efuse {

namespace {

struct InputError {
    std::string message;
};

struct Fuse {
    std::string field_name;
    std::string group;
    std::string efuse_block;
    std::optional<long long> bit_start;
    std::optional<long long> bit_count;
    std::optional<std::string> define;
    std::string comment;
};

std::string strip(const std::string& s) {
    std::size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::vector<std::string> split_lines(const std::string& text) {
    std::vector<std::string> lines;
    std::string cur;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\r') {
            lines.push_back(cur);
            cur.clear();
            if (i + 1 < text.size() && text[i + 1] == '\n') ++i;
        } else if (text[i] == '\n') {
            lines.push_back(cur);
            cur.clear();
        } else {
            cur += text[i];
        }
    }
    if (!cur.empty()) lines.push_back(cur);
    return lines;
}

// os.path.expandvars followed by the check for an unknown variable at the start of the line.
std::string expand_vars(const std::string& s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '$' || i + 1 >= s.size()) {
            out += s[i];
            continue;
        }
        std::string name;
        std::size_t end = i + 1;
        if (s[i + 1] == '{') {
            const std::size_t close = s.find('}', i + 2);
            if (close == std::string::npos) {
                out += s[i];
                continue;
            }
            name = s.substr(i + 2, close - i - 2);
            end = close + 1;
        } else {
            while (end < s.size() && (std::isalnum(static_cast<unsigned char>(s[end])) || s[end] == '_')) ++end;
            name = s.substr(i + 1, end - i - 1);
            if (name.empty()) {
                out += s[i];
                continue;
            }
        }
        const char* value = std::getenv(name.c_str());
        out += value ? std::string(value) : s.substr(i, end - i);
        i = end - 1;
    }
    if (out.size() >= 2 && out[0] == '$' && (std::isalpha(static_cast<unsigned char>(out[1])) || out[1] == '_')) {
        std::size_t e = 1;
        while (e < out.size() && (std::isalnum(static_cast<unsigned char>(out[e])) || out[e] == '_')) ++e;
        throw InputError{"unknown variable '" + out.substr(1, e - 1) + "'"};
    }
    return out;
}

// Python's int(v, 0).
long long parse_int(const std::string& v) {
    std::string s = v;
    bool neg = false;
    if (!s.empty() && (s[0] == '-' || s[0] == '+')) {
        neg = s[0] == '-';
        s = s.substr(1);
    }
    int base = 10;
    if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        s = s.substr(2);
    } else if (s.size() > 2 && s[0] == '0' && (s[1] == 'o' || s[1] == 'O')) {
        base = 8;
        s = s.substr(2);
    } else if (s.size() > 2 && s[0] == '0' && (s[1] == 'b' || s[1] == 'B')) {
        base = 2;
        s = s.substr(2);
    }
    if (s.empty()) throw InputError{"Invalid field value " + v};
    std::size_t used = 0;
    long long n = 0;
    try {
        n = std::stoll(s, &used, base);
    } catch (const std::exception&) {
        throw InputError{"Invalid field value " + v};
    }
    if (used != s.size()) throw InputError{"Invalid field value " + v};
    return neg ? -n : n;
}


// The rules of efuse_table_gen.py that depend on the chip: the blocks a table may use,
// the size of EFUSE_BLK0, and whether the ESP32 layout (last free bit defines) is written.
struct ChipRules {
    std::vector<std::string> blocks;
    std::string blocks_text; // for the error message
    int blk0_bits = 256;
    bool esp32_layout = false;
};

ChipRules rules_for(const std::string& idf_target) {
    ChipRules r;
    if (idf_target == "esp32") {
        r.blocks = {"EFUSE_BLK0", "EFUSE_BLK1", "EFUSE_BLK2", "EFUSE_BLK3"};
        r.blocks_text = "EFUSE_BLK0..EFUSE_BLK3";
        r.esp32_layout = true;
    } else {
        for (int i = 0; i <= 10; ++i) r.blocks.push_back("EFUSE_BLK" + std::to_string(i));
        r.blocks_text = "EFUSE_BLK0..EFUSE_BLK10";
    }
    if (idf_target == "esp32s31") r.blk0_bits = 288;
    return r;
}

int max_bits_of_block(const std::string& block, int max_blk_len, const ChipRules& rules) {
    if (block == "EFUSE_BLK0") return rules.blk0_bits;
    return max_blk_len;
}

Fuse fuse_from_csv(const std::string& line, int max_blk_len, const ChipRules& rules, std::string& define_out) {
    (void)define_out;
    const std::string with_defaults = line + ",,,,";
    std::vector<std::string> fields;
    std::string cur;
    for (char c : with_defaults) {
        if (c == ',') {
            fields.push_back(strip(cur));
            cur.clear();
        } else {
            cur += c;
        }
    }
    fields.push_back(strip(cur));
    Fuse f;
    f.field_name = fields[0];
    const std::string& block = fields[1];
    if (block.empty()) throw InputError{"Field 'efuse_block' can't be left empty."};
    if (std::find(rules.blocks.begin(), rules.blocks.end(), block) == rules.blocks.end()) {
        throw InputError{"Field 'efuse_block' should be one of " + rules.blocks_text};
    }
    f.efuse_block = block;
    f.bit_start = fields[2].empty() ? std::nullopt : std::optional<long long>(parse_int(fields[2]));
    if (fields[3] == "MAX_BLK_LEN") {
        f.define = fields[3];
        f.bit_count = max_bits_of_block(block, max_blk_len, rules);
    } else {
        f.bit_count = fields[3].empty() ? std::nullopt : std::optional<long long>(parse_int(fields[3]));
    }
    if (!f.bit_count || *f.bit_count == 0) throw InputError{"Field bit_count can't be empty"};
    std::string comment = fields[4];
    while (!comment.empty() && comment.back() == '\\') comment.pop_back();
    f.comment = strip(comment);
    return f;
}

std::string get_copyright(int year) {
    return "/*\n * SPDX-FileCopyrightText: 2017-" + std::to_string(year) +
           " Espressif Systems (Shanghai) CO LTD\n *\n * SPDX-License-Identifier: Apache-2.0\n */\n";
}

std::string md5_hex(const std::string& text);

class Table {
public:
    std::vector<Fuse> fuses;
    std::string md5_digest;
    int max_blk_len = 256;
    ChipRules rules;

    void verify_duplicate_name() {
        std::vector<std::string> names;
        for (const Fuse& p : fuses) names.push_back(p.field_name);
        for (const Fuse& p : fuses) {
            if (p.field_name.find('.') != std::string::npos) names.push_back(replace_dots(p.field_name));
        }
        std::map<std::string, int> counts;
        for (const std::string& n : names) counts[n]++;
        std::set<std::string> duplicates;
        for (const auto& [n, c] : counts) {
            if (c > 1) duplicates.insert(n);
        }
        if (duplicates.empty()) return;
        bool error = false;
        for (const Fuse& p : fuses) {
            const std::string field = p.field_name + p.group;
            if (!field.empty() && duplicates.count(field)) {
                error = true;
                std::cerr << "Field at " << p.field_name << ", " << p.efuse_block << ", " << (p.bit_start ? *p.bit_start : 0) << ", "
                          << (p.bit_count ? *p.bit_count : 0) << " have duplicate field_name\n";
            }
        }
        if (error) throw InputError{"Field names must be unique"};
    }

    void check_struct_field_name() const {
        for (const Fuse& p : fuses) {
            if (p.field_name.find('.') == std::string::npos) continue;
            std::string name;
            for (const std::string& sub : split_dots(p.field_name, true)) {
                name = name.empty() ? sub : name + "." + sub;
                bool missed = true;
                for (const Fuse& d : fuses) {
                    if (&p != &d && p.efuse_block == d.efuse_block && name == d.field_name) missed = false;
                }
                if (missed) throw InputError{name + " is not found"};
            }
        }
    }

    static std::string check(const Fuse& p, const Fuse& n) {
        const long long left = *n.bit_start;
        const long long right = *n.bit_start + *n.bit_count - 1;
        const long long start = *p.bit_start;
        const long long end = *p.bit_start + *p.bit_count - 1;
        if (left <= start && start <= right) {
            if (left <= end && end <= right) return "included in";
            return "intersected with";
        }
        if (left <= end && end <= right) return "intersected with";
        if (start <= left && right <= end) return "wraps";
        return "ok";
    }

    [[noreturn]] static void print_error(const Fuse& p, const Fuse& n, const std::string& state) {
        throw InputError{"Field at " + p.field_name + ", " + p.efuse_block + ", " + std::to_string(*p.bit_start) + ", " +
                         std::to_string(*p.bit_count) + "  " + state + "  " + n.field_name + ", " + n.efuse_block + ", " +
                         std::to_string(*n.bit_start) + ", " + std::to_string(*n.bit_count)};
    }

    void verify(const std::string& type_table) {
        for (const Fuse& p : fuses) {
            if (!p.efuse_block.size()) throw InputError{"Entry " + p.field_name + " invalid: efuse_block field is not set"};
            if (!p.bit_count) throw InputError{"Entry " + p.field_name + " invalid: bit_count field is not set"};
            const int max_bits = max_bits_of_block(p.efuse_block, max_blk_len, rules);
            if (*p.bit_start + *p.bit_count > max_bits) {
                throw InputError{"Entry " + p.field_name + " invalid: The field is outside the boundaries(max_bits = " +
                                 std::to_string(max_bits) + ") of the " + p.efuse_block + " block"};
            }
        }
        verify_duplicate_name();
        if (type_table != "custom_table") check_struct_field_name();
        for (const Fuse& p : fuses) {
            for (const Fuse& n : fuses) {
                if (&p == &n || p.efuse_block != n.efuse_block) continue;
                std::string state = check(p, n);
                if (state == "ok") continue;
                if (p.field_name.find('.') != std::string::npos) {
                    std::string name;
                    for (const std::string& sub : split_dots(p.field_name, false)) {
                        name = name.empty() ? sub : name + "." + sub;
                        for (const Fuse& d : fuses) {
                            if (&p == &d || p.efuse_block != d.efuse_block || name != d.field_name) continue;
                            state = check(p, d);
                            if (state == "included in") break;
                            if (state != "intersected with") state = "out of range";
                            print_error(p, d, state);
                        }
                    }
                    continue;
                }
                if (n.field_name.find('.') != std::string::npos) continue;
                print_error(p, n, state);
            }
        }
    }

    void calc_md5() {
        std::string txt;
        for (const Fuse& p : fuses) {
            txt += p.field_name + " " + p.efuse_block + " " + std::to_string(*p.bit_start) + " " + bit_count_text(p, true) + " " +
                   p.comment + "\n";
        }
        md5_digest = md5_hex(txt);
    }

    static std::string bit_count_text(const Fuse& p, bool check_define) {
        if (check_define && p.define) return *p.define;
        return std::to_string(*p.bit_count);
    }

    // The last free bit of a block (the MAX_BLK_LEN case returns the define name itself).
    std::optional<std::string> last_free_bit(const std::string& blk) const {
        long long last_used = 0;
        for (const Fuse& p : fuses) {
            if (p.efuse_block != blk) continue;
            if (p.define) return bit_count_text(p, true);
            if (last_used < *p.bit_start + *p.bit_count) last_used = *p.bit_start + *p.bit_count;
        }
        if (last_used == 0) return std::nullopt;
        return std::to_string(last_used);
    }

    std::string to_header(const std::string& file_name, int year) const {
        std::vector<std::string> rows = {get_copyright(year)};
        const std::vector<std::string> head = {
            "#ifdef __cplusplus", "extern \"C\" {", "#endif", "", "#include \"esp_efuse.h\"", "",
            "// md5_digest_table " + md5_digest,
            "// This file was generated from the file " + file_name + ".csv. DO NOT CHANGE THIS FILE MANUALLY.",
            "// If you want to change some fields, you need to change " + file_name + ".csv file",
            "// then run `efuse_common_table` or `efuse_custom_table` command it will generate this file.",
            "// To show efuse_table run the command 'show_efuse_table'.", "", ""};
        rows.insert(rows.end(), head.begin(), head.end());
        std::string last;
        for (const Fuse& p : fuses) {
            if (p.field_name == last) continue;
            const std::string name = "ESP_EFUSE_" + replace_dots(p.field_name);
            rows.push_back("extern const esp_efuse_desc_t* " + name + "[];");
            for (const std::string& alt : alt_names(p.comment)) {
                rows.push_back("#define ESP_EFUSE_" + replace_dots(alt) + " " + name);
            }
            last = p.field_name;
        }
        rows.insert(rows.end(), {"", "#ifdef __cplusplus", "}", "#endif", ""});
        return join(rows);
    }

    std::string to_c_file(const std::string& file_name, bool debug, int year) const {
        std::vector<std::string> rows = {get_copyright(year)};
        rows.insert(rows.end(), {"#include \"sdkconfig.h\"", "#include \"esp_efuse.h\"", "#include <assert.h>",
                                 "#include \"" + file_name + ".h\"", "",
                                 "// md5_digest_table " + md5_digest,
                                 "// This file was generated from the file " + file_name + ".csv. DO NOT CHANGE THIS FILE MANUALLY.",
                                 "// If you want to change some fields, you need to change " + file_name + ".csv file",
                                 "// then run `efuse_common_table` or `efuse_custom_table` command it will generate this file.",
                                 "// To show efuse_table run the command 'show_efuse_table'."});
        rows.push_back("");
        if (rules.esp32_layout) {
            rows.push_back("#define MAX_BLK_LEN CONFIG_EFUSE_MAX_BLK_LEN");
            rows.push_back("");
            const auto b1 = last_free_bit("EFUSE_BLK1");
            const auto b2 = last_free_bit("EFUSE_BLK2");
            const auto b3 = last_free_bit("EFUSE_BLK3");
            rows.push_back("// The last free bit in the block is counted over the entire file.");
            if (b1) rows.push_back("#define LAST_FREE_BIT_BLK1 " + *b1);
            if (b2) rows.push_back("#define LAST_FREE_BIT_BLK2 " + *b2);
            if (b3) rows.push_back("#define LAST_FREE_BIT_BLK3 " + *b3);
            rows.push_back("");
            const std::string assert_text =
                "\"The eFuse table does not match the coding scheme. Edit the table and restart the efuse_common_table or "
                "efuse_custom_table command to regenerate the new files.\");";
            if (b1) rows.push_back("_Static_assert(LAST_FREE_BIT_BLK1 <= MAX_BLK_LEN, " + assert_text);
            if (b2) rows.push_back("_Static_assert(LAST_FREE_BIT_BLK2 <= MAX_BLK_LEN, " + assert_text);
            if (b3) rows.push_back("_Static_assert(LAST_FREE_BIT_BLK3 <= MAX_BLK_LEN, " + assert_text);
            rows.push_back("");
        }
        std::string last;
        for (const Fuse& p : fuses) {
            if (p.field_name != last) {
                if (!last.empty()) rows.push_back("};\n");
                rows.push_back("static const esp_efuse_desc_t " + replace_dots(p.field_name) + "[] = {");
                last = p.field_name;
            }
            rows.push_back(struct_text(p, debug) + ",");
        }
        rows.push_back("};\n");
        rows.push_back("\n\n\n");
        last.clear();
        for (const Fuse& p : fuses) {
            if (p.field_name != last) {
                if (!last.empty()) rows.insert(rows.end(), {"    NULL", "};\n"});
                rows.push_back("const esp_efuse_desc_t* ESP_EFUSE_" + replace_dots(p.field_name) + "[] = {");
            }
            last = p.field_name;
            const std::string index = p.group.empty() ? "0" : p.group;
            rows.push_back("    &" + replace_dots(p.field_name) + "[" + index + "],    \t\t// " + p.comment);
        }
        rows.insert(rows.end(), {"    NULL", "};\n"});
        return join(rows);
    }

    std::string struct_text(const Fuse& p, bool debug) const {
        std::string start = "    {";
        if (debug) start = "    {\"" + p.field_name + "\" ,";
        return start + p.efuse_block + ", " + std::to_string(*p.bit_start) + ", " + bit_count_text(p, true) + "}, \t // " + p.comment;
    }

    static std::vector<std::string> alt_names(const std::string& comment) {
        static const std::regex re(R"(^\[(.*?)\])");
        std::smatch m;
        std::vector<std::string> out;
        if (!std::regex_search(comment, m, re)) return out;
        std::string cur;
        for (char c : m[1].str()) {
            if (std::isspace(static_cast<unsigned char>(c))) {
                if (!cur.empty()) out.push_back(cur);
                cur.clear();
            } else {
                cur += c;
            }
        }
        if (!cur.empty()) out.push_back(cur);
        return out;
    }

    static std::string replace_dots(std::string s) {
        std::replace(s.begin(), s.end(), '.', '_');
        return s;
    }

    static std::vector<std::string> split_dots(const std::string& s, bool drop_last) {
        std::vector<std::string> parts;
        std::string cur;
        for (char c : s) {
            if (c == '.') {
                parts.push_back(cur);
                cur.clear();
            } else {
                cur += c;
            }
        }
        parts.push_back(cur);
        if (drop_last && !parts.empty()) parts.pop_back();
        return parts;
    }

    static std::string join(const std::vector<std::string>& rows) {
        std::string out;
        for (std::size_t i = 0; i < rows.size(); ++i) out += (i ? "\n" : "") + rows[i];
        return out;
    }
};

std::string md5_hex(const std::string& text) {
    static const std::uint32_t K[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
    static const int R[64] = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
                              5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20,
                              4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
                              6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};
    std::uint32_t h[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
    std::vector<std::uint8_t> msg(text.begin(), text.end());
    const std::uint64_t bits = static_cast<std::uint64_t>(text.size()) * 8;
    msg.push_back(0x80);
    while (msg.size() % 64 != 56) msg.push_back(0);
    for (int i = 0; i < 8; ++i) msg.push_back(static_cast<std::uint8_t>(bits >> (8 * i)));
    for (std::size_t off = 0; off < msg.size(); off += 64) {
        std::uint32_t w[16];
        for (int i = 0; i < 16; ++i) {
            const std::size_t p = off + static_cast<std::size_t>(i) * 4;
            w[i] = msg[p] | (msg[p + 1] << 8) | (msg[p + 2] << 16) | (std::uint32_t(msg[p + 3]) << 24);
        }
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        for (int i = 0; i < 64; ++i) {
            std::uint32_t f;
            int g;
            if (i < 16) {
                f = (b & c) | (~b & d);
                g = i;
            } else if (i < 32) {
                f = (d & b) | (~d & c);
                g = (5 * i + 1) % 16;
            } else if (i < 48) {
                f = b ^ c ^ d;
                g = (3 * i + 5) % 16;
            } else {
                f = c ^ (b | ~d);
                g = (7 * i) % 16;
            }
            const std::uint32_t t = d;
            d = c;
            c = b;
            const std::uint32_t x = a + f + K[i] + w[g];
            b = b + ((x << R[i]) | (x >> (32 - R[i])));
            a = t;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
    }
    static const char* hex = "0123456789abcdef";
    std::string out;
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            const std::uint8_t byte = static_cast<std::uint8_t>(h[i] >> (8 * j));
            out += hex[byte >> 4];
            out += hex[byte & 0xF];
        }
    }
    return out;
}

} // namespace

bool build_table(const std::string& csv, const std::string& file_name, const std::string& idf_target,
                 int max_blk_len, bool debug, int current_year, Output& out, std::string& error) {
    try {
        Table t;
        t.max_blk_len = max_blk_len;
        t.rules = rules_for(idf_target);
        const std::vector<std::string> lines = split_lines(csv);
        for (std::size_t i = 0; i < lines.size(); ++i) {
            const std::string line = strip(expand_vars(lines[i]));
            if (line.empty() || line[0] == '#') continue;
            std::string unused;
            try {
                t.fuses.push_back(fuse_from_csv(line, max_blk_len, t.rules, unused));
            } catch (const InputError& e) {
                throw InputError{"Error at line " + std::to_string(i + 1) + ": " + e.message};
            }
        }
        // Missing bit_start follows the previous field of the same block.
        std::string last_block;
        bool have_last = false;
        long long last_end = 0;
        for (Fuse& f : t.fuses) {
            if (!have_last || last_block != f.efuse_block) last_end = 0;
            if (!f.bit_start) f.bit_start = last_end;
            last_end = *f.bit_start + *f.bit_count;
            last_block = f.efuse_block;
            have_last = true;
        }
        t.verify_duplicate_name();
        // Missing field_name copies the previous one.
        const Fuse* last = nullptr;
        for (Fuse& f : t.fuses) {
            if (f.field_name.empty() && last == nullptr) throw InputError{"missing field name"};
            if (f.field_name.empty() && last != nullptr) f.field_name = last->field_name;
            last = &f;
        }
        // Repeated names get group numbers 0, 1, ...
        std::map<std::string, int> counts;
        for (const Fuse& f : t.fuses) counts[f.field_name]++;
        std::map<std::string, int> index;
        for (Fuse& f : t.fuses) {
            if (counts[f.field_name] > 1) {
                f.group = std::to_string(index[f.field_name]++);
            }
        }
        t.verify_duplicate_name();
        t.calc_md5();
        t.verify("common_table");
        out.md5 = t.md5_digest;
        out.header = t.to_header(file_name, current_year);
        out.source = t.to_c_file(file_name, debug, current_year);
        return true;
    } catch (const InputError& e) {
        error = e.message;
        return false;
    }
}

} // namespace esp::efuse
