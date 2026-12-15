#include "esp_errcodes.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <regex>
#include <set>
#include <sstream>

namespace esp::errcodes {

namespace {

namespace fs = std::filesystem;

struct ErrCode {
    std::string name;
    std::string file;
    bool has_value = false;
    long long value = 0;
    std::string base_name;
    long long base_offset = 0;
    std::string comment;
};

std::string strip(const std::string& s) {
    std::size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string rstrip_chars(const std::string& s, char c) {
    std::size_t b = s.size();
    while (b > 0 && s[b - 1] == c) --b;
    return s.substr(0, b);
}

// Python's int(s, 16 or 10) for the forms accepted by _parse_number.
bool parse_number(const std::string& text, long long& out) {
    const std::string s = strip(text);
    static const std::regex hex_re(R"(^0x([0-9A-Fa-f]+)$)");
    static const std::regex dec_re(R"(^(-?[0-9]+)$)");
    std::smatch m;
    if (std::regex_match(s, m, hex_re)) {
        out = static_cast<long long>(std::stoull(m[1].str(), nullptr, 16));
        return true;
    }
    if (std::regex_match(s, m, dec_re)) {
        out = std::stoll(m[1].str(), nullptr, 10);
        return true;
    }
    return false;
}

// _parse_define_value of err_codes_extract.py.
void parse_define_value(const std::string& raw, bool& has_value, long long& value, std::string& base_name,
                        long long& base_offset) {
    std::string v = strip(raw);
    static const std::regex paren_re(R"(^\((.+)\)$)");
    static const std::regex base_re(R"((\w+)\s*\+\s*(.+))");
    static const std::regex word_re(R"(^(\w+)$)");
    std::smatch m;
    has_value = false;
    value = 0;
    base_name.clear();
    base_offset = 0;
    if (std::regex_match(v, m, paren_re)) v = strip(m[1].str());
    if (std::regex_search(v, m, base_re, std::regex_constants::match_continuous)) {
        base_name = m[1].str();
        long long off = 0;
        if (parse_number(m[2].str(), off)) base_offset = off;
        return;
    }
    long long num = 0;
    if (parse_number(v, num)) {
        has_value = true;
        value = num;
        return;
    }
    if (std::regex_match(v, m, word_re)) base_name = m[1].str();
}

// Lines of a file as Python's text mode reads them (\r\n and \r become \n).
bool read_lines(const std::string& path, std::vector<std::string>& lines, bool& decode_ok) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::stringstream ss;
    ss << in.rdbuf();
    const std::string data = ss.str();
    decode_ok = true;
    for (std::size_t i = 0; i < data.size();) {
        const unsigned char c = static_cast<unsigned char>(data[i]);
        if (c >= 0x80) {
            std::size_t n = (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
            if (n == 0 || i + n > data.size()) {
                decode_ok = false;
                break;
            }
            for (std::size_t k = 1; k < n; ++k) {
                if ((static_cast<unsigned char>(data[i + k]) >> 6) != 0x2) decode_ok = false;
            }
            i += n;
        } else {
            ++i;
        }
    }
    if (!decode_ok) return true;
    std::string cur;
    for (std::size_t i = 0; i < data.size(); ++i) {
        const char c = data[i];
        if (c == '\r') {
            lines.push_back(cur);
            cur.clear();
            if (i + 1 < data.size() && data[i + 1] == '\n') ++i;
        } else if (c == '\n') {
            lines.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) lines.push_back(cur);
    return true;
}

std::vector<ErrCode> extract_from_file(const std::string& path, const std::string& rel, std::string& error) {
    std::vector<ErrCode> results;
    std::vector<std::string> lines;
    bool decode_ok = true;
    if (!read_lines(path, lines, decode_ok)) {
        error = "не открыт " + path;
        return results;
    }
    if (!decode_ok) {
        std::cerr << "Cannot decode " << path << ", skipping\n";
        return results;
    }
    static const std::regex define_re(
        R"(^\s*#\s*define\s+(ESP_ERR_\w+|ESP_OK\w*|ESP_FAIL)\s+(.*?)(?:\s*/\*[*!]?<?\s*(.*?)\s*\*/)?(?:\s*/{2,3}\s*!?<?\s*(.*))?$)");
    static const std::regex comment_re(R"(\s*/\*[*!]?<?\s*(.*?)\s*\*/)");
    static const std::regex comment_open_re(R"(\s*/\*[*!]?<?\s*(.*))");
    static const std::regex comment2_re(R"(\s*/{2,3}\s*!?<?\s*(.*))");
    for (const std::string& line : lines) {
        std::smatch m;
        if (!std::regex_match(line, m, define_re)) continue;
        const std::string name = m[1].str();
        std::string value_str = strip(m[2].str());
        std::string comment = strip(m[3].matched && !m[3].str().empty() ? m[3].str() : (m[4].matched ? m[4].str() : ""));
        if (std::regex_search(value_str, m, comment_re)) {
            if (comment.empty()) comment = strip(m[1].str());
            value_str = strip(value_str.substr(0, static_cast<std::size_t>(m.position(0))));
        }
        if (std::regex_search(value_str, m, comment_open_re)) {
            if (comment.empty()) comment = rstrip_chars(strip(m[1].str()), ',');
            value_str = strip(value_str.substr(0, static_cast<std::size_t>(m.position(0))));
        }
        if (std::regex_search(value_str, m, comment2_re)) {
            if (comment.empty()) comment = strip(m[1].str());
            value_str = strip(value_str.substr(0, static_cast<std::size_t>(m.position(0))));
        }
        ErrCode ec;
        ec.name = name;
        ec.file = rel;
        ec.comment = comment;
        parse_define_value(value_str, ec.has_value, ec.value, ec.base_name, ec.base_offset);
        results.push_back(ec);
    }
    return results;
}

std::vector<ErrCode> resolve(std::vector<ErrCode>& codes) {
    std::map<std::string, long long> resolved;
    std::vector<ErrCode*> unresolved;
    for (ErrCode& ec : codes) {
        if (ec.has_value) resolved[ec.name] = ec.value;
        else unresolved.push_back(&ec);
    }
    for (int iter = 0; iter < 10; ++iter) {
        std::vector<ErrCode*> still;
        for (ErrCode* ec : unresolved) {
            const auto it = resolved.find(ec->base_name);
            if (it != resolved.end()) {
                ec->value = it->second + ec->base_offset;
                ec->has_value = true;
                resolved[ec->name] = ec->value;
            } else {
                still.push_back(ec);
            }
        }
        if (still.size() == unresolved.size()) break;
        unresolved = still;
    }
    for (ErrCode* ec : unresolved) {
        std::cerr << "WARNING: Cannot resolve " << ec->name << " (depends on " << ec->base_name << ") in " << ec->file << "\n";
    }
    std::vector<ErrCode> out;
    for (const ErrCode& ec : codes) {
        if (ec.has_value) out.push_back(ec);
    }
    return out;
}

std::string relpath(const std::string& path, const std::string& base) {
    const fs::path rel = fs::path(path).lexically_relative(fs::path(base));
    return rel.empty() ? "." : rel.string();
}

std::vector<std::string> validate(const std::vector<ErrCode>& codes) {
    std::vector<std::string> errors;
    std::map<long long, std::vector<const ErrCode*>> by_value;
    for (const ErrCode& ec : codes) {
        if (!ec.has_value || (ec.name.size() >= 5 && ec.name.compare(ec.name.size() - 5, 5, "_BASE") == 0)) continue;
        by_value[ec.value].push_back(&ec);
    }
    for (const auto& [value, list] : by_value) {
        std::set<std::string> names;
        for (const ErrCode* ec : list) names.insert(ec->name);
        if (names.size() > 1) {
            std::string joined;
            for (const ErrCode* ec : list) joined += (joined.empty() ? "" : ", ") + ec->name + " (" + ec->file + ")";
            std::ostringstream o;
            o << "Duplicate value 0x" << std::hex << static_cast<unsigned long long>(static_cast<unsigned int>(value)) << std::dec
              << " (" << value << "): " << joined;
            errors.push_back(o.str());
        }
    }
    std::map<std::string, std::vector<const ErrCode*>> by_name;
    for (const ErrCode& ec : codes) {
        if (ec.has_value) by_name[ec.name].push_back(&ec);
    }
    for (const auto& [name, list] : by_name) {
        std::set<long long> values;
        for (const ErrCode* ec : list) values.insert(ec->value);
        if (values.size() > 1) {
            std::string joined;
            for (const ErrCode* ec : list) joined += (joined.empty() ? "" : ", ") + std::to_string(ec->value) + " in " + ec->file;
            errors.push_back("Conflicting definitions for " + name + ": " + joined);
        }
    }
    return errors;
}

// One CSV field, quoted when it has a comma, a quote or a line break (csv.writer's QUOTE_MINIMAL).
std::string csv_field(const std::string& s) {
    if (s.find_first_of(",\"\r\n") == std::string::npos) return s;
    std::string out = "\"";
    for (char c : s) {
        if (c == '"') out += "\"\"";
        else out += c;
    }
    return out + "\"";
}

// Parses CSV text with quoted fields; the first row is the header.
std::vector<std::map<std::string, std::string>> parse_csv(const std::string& text, std::string& error) {
    std::vector<std::vector<std::string>> rows;
    std::vector<std::string> row;
    std::string field;
    bool quoted = false, in_quotes = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (in_quotes) {
            if (c == '"') {
                if (i + 1 < text.size() && text[i + 1] == '"') {
                    field += '"';
                    ++i;
                } else {
                    in_quotes = false;
                }
            } else {
                field += c;
            }
            continue;
        }
        if (c == '"' && field.empty() && !quoted) {
            in_quotes = true;
            quoted = true;
        } else if (c == ',') {
            row.push_back(field);
            field.clear();
            quoted = false;
        } else if (c == '\r' || c == '\n') {
            if (c == '\r' && i + 1 < text.size() && text[i + 1] == '\n') ++i;
            row.push_back(field);
            field.clear();
            quoted = false;
            if (!(row.size() == 1 && row[0].empty())) rows.push_back(row);
            row.clear();
        } else {
            field += c;
        }
    }
    if (in_quotes) {
        error = "unterminated quoted field in CSV";
        return {};
    }
    if (!field.empty() || !row.empty()) {
        row.push_back(field);
        rows.push_back(row);
    }
    std::vector<std::map<std::string, std::string>> out;
    if (rows.empty()) return out;
    const std::vector<std::string>& header = rows[0];
    for (std::size_t r = 1; r < rows.size(); ++r) {
        std::map<std::string, std::string> rec;
        for (std::size_t c = 0; c < header.size(); ++c) rec[header[c]] = c < rows[r].size() ? rows[r][c] : "";
        out.push_back(rec);
    }
    return out;
}

std::string infer_include_path(const std::string& file_path) {
    std::vector<std::string> parts;
    std::string cur;
    for (char c : file_path) {
        if (c == '\\' || c == '/') {
            parts.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    parts.push_back(cur);
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (parts[i] == "include") {
            std::string out;
            for (std::size_t k = i + 1; k < parts.size(); ++k) out += (out.empty() ? "" : "/") + parts[k];
            return out;
        }
    }
    return fs::path(file_path).filename().string();
}

std::string replace_all(std::string s, const std::string& from, const std::string& to) {
    std::size_t at = 0;
    while ((at = s.find(from, at)) != std::string::npos) {
        s.replace(at, from.size(), to);
        at += to.size();
    }
    return s;
}

} // namespace

bool extract_csv(const std::vector<std::string>& headers, const std::vector<std::string>& context_headers,
                 const std::string& base_path, bool do_validate, std::string& csv, std::string& error) {
    std::set<std::string> context_names;
    std::vector<ErrCode> all;
    for (const std::string& h : context_headers) {
        std::string err;
        for (const ErrCode& ec : extract_from_file(h, relpath(h, base_path), err)) {
            context_names.insert(ec.name);
            all.push_back(ec);
        }
        if (!err.empty()) {
            error = err;
            return false;
        }
    }
    for (const std::string& h : headers) {
        std::string err;
        for (const ErrCode& ec : extract_from_file(h, relpath(h, base_path), err)) all.push_back(ec);
        if (!err.empty()) {
            error = err;
            return false;
        }
    }
    std::vector<ErrCode> resolved_codes = resolve(all);
    if (!context_names.empty()) {
        std::vector<ErrCode> kept;
        for (const ErrCode& ec : resolved_codes) {
            if (!context_names.count(ec.name)) kept.push_back(ec);
        }
        resolved_codes = kept;
    }
    if (do_validate) {
        const std::vector<std::string> errors = validate(resolved_codes);
        if (!errors.empty()) {
            error = "Validation FAILED with " + std::to_string(errors.size()) + " error(s):";
            for (const std::string& e : errors) error += "\n  " + e;
            return false;
        }
    }
    std::set<std::string> seen;
    std::vector<ErrCode> unique;
    for (const ErrCode& ec : resolved_codes) {
        if (seen.insert(ec.name).second) unique.push_back(ec);
    }
    std::stable_sort(unique.begin(), unique.end(), [](const ErrCode& a, const ErrCode& b) {
        if (a.value != b.value) return a.value < b.value;
        return a.name < b.name;
    });
    csv = "name,value,file,comment\r\n";
    for (const ErrCode& ec : unique) {
        csv += csv_field(ec.name) + "," + std::to_string(ec.value) + "," + csv_field(ec.file) + "," + csv_field(ec.comment) + "\r\n";
    }
    return true;
}

bool generate_c(const std::string& csv_text, const std::string& component, const std::vector<std::string>& headers_in,
                int current_year, std::string& source, std::string& error) {
    const auto rows = parse_csv(csv_text, error);
    if (!error.empty()) return false;
    struct Entry {
        std::string name;
        std::string comment;
    };
    std::vector<Entry> entries;
    for (const auto& row : rows) {
        const auto v = row.find("value");
        if (v == row.end()) {
            error = "CSV without a value column";
            return false;
        }
        const std::string& name = row.at("name");
        const auto c = row.find("comment");
        entries.push_back({name, c == row.end() ? "" : c->second});
    }
    std::vector<std::string> headers = headers_in;
    if (headers.empty()) {
        std::set<std::string> seen;
        for (const auto& row : rows) {
            const auto f = row.find("file");
            if (f == row.end() || f->second.empty() || seen.count(f->second)) continue;
            seen.insert(f->second);
            const std::string inc = infer_include_path(f->second);
            if (std::find(headers.begin(), headers.end(), inc) == headers.end()) headers.push_back(inc);
        }
    }
    std::vector<std::string> lines;
    lines.push_back("/*");
    lines.push_back(" * SPDX-FileCopyrightText: " + std::to_string(current_year) + " Espressif Systems (Shanghai) CO LTD");
    lines.push_back(" *");
    lines.push_back(" * SPDX-License-Identifier: Apache-2.0");
    lines.push_back(" */");
    lines.push_back("");
    lines.push_back("// Auto-generated by err_codes_to_c.py \xe2\x80\x94 do not edit");
    lines.push_back("");
    lines.push_back("#include \"esp_err.h\"");
    lines.push_back("#include \"esp_err_msg.h\"");
    lines.push_back("#include \"esp_attr.h\"");
    lines.push_back("");
    const std::set<std::string> already = {"esp_err.h", "esp_err_msg.h", "esp_attr.h"};
    for (const std::string& h : headers) {
        if (already.count(h)) continue;
        lines.push_back("#if __has_include(\"" + h + "\")");
        lines.push_back("#include \"" + h + "\"");
        lines.push_back("#endif");
    }
    lines.push_back("");
    lines.push_back("#ifdef CONFIG_ESP_ERR_TO_NAME_LOOKUP");
    lines.push_back("");
    const std::string safe = replace_all(replace_all(component, "-", "_"), ".", "_");
    const std::string symbol = "esp_err_msg_" + safe;
    lines.push_back("// Force-link symbol for " + component + " error codes");
    lines.push_back("const int " + symbol + "_include = 0;");
    lines.push_back("");
    if (!entries.empty()) {
        lines.push_back("static const esp_err_msg_t " + symbol + "[]");
        lines.push_back("    PLACE_IN_SECTION(\"esp_err_msg_tbl\") = {");
        for (const Entry& e : entries) {
            const std::string comment_str = e.comment.empty() ? "" : "  /* " + e.comment + " */";
            lines.push_back("#ifdef " + e.name);
            lines.push_back("    { " + e.name + ", \"" + e.name + "\" },");
            lines.back() += comment_str;
            lines.push_back("#endif");
        }
        lines.push_back("};");
    }
    lines.push_back("");
    lines.push_back("#endif // CONFIG_ESP_ERR_TO_NAME_LOOKUP");
    lines.push_back("");
    source.clear();
    for (std::size_t i = 0; i < lines.size(); ++i) source += (i ? "\n" : "") + lines[i];
    return true;
}

} // namespace esp::errcodes
