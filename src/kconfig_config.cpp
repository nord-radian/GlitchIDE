#include "kconfig_config.hpp"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>

namespace kconfig {

namespace {

std::string trim(const std::string& s) {
    std::size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

// Text of a quoted value: the quotes are removed and \" and \\ are unescaped.
std::string unquote(const std::string& v) {
    if (v.size() < 2 || v[0] != '"') return v;
    std::string out;
    for (std::size_t i = 1; i < v.size(); ++i) {
        if (v[i] == '"') break;
        if (v[i] == '\\' && i + 1 < v.size()) ++i;
        out += v[i];
    }
    return out;
}

std::string escape(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '\\' || c == '"') out += '\\';
        out += c;
    }
    return out;
}

} // namespace

bool load_config(const std::string& path, const Renames* renames, std::map<std::string, std::string>& values,
                 std::string& error) {
    std::ifstream in(path);
    if (!in) {
        error = "не открыт файл конфигурации: " + path;
        return false;
    }
    const std::string kPrefix = "CONFIG_";
    std::string raw;
    int no = 0;
    while (std::getline(in, raw)) {
        ++no;
        if (!raw.empty() && raw.back() == '\r') raw.pop_back();
        const std::string line = trim(raw);
        if (line.empty()) continue;
        std::string name, value;
        if (line[0] == '#') {
            const std::string suffix = " is not set";
            const std::string head = "# " + kPrefix;
            if (line.compare(0, head.size(), head) != 0 || line.size() < head.size() + suffix.size() ||
                line.compare(line.size() - suffix.size(), suffix.size(), suffix) != 0) {
                continue;
            }
            name = line.substr(head.size(), line.size() - head.size() - suffix.size());
            value = "n";
        } else {
            if (line.compare(0, kPrefix.size(), kPrefix) != 0) {
                error = path + ":" + std::to_string(no) + ": ожидается CONFIG_";
                return false;
            }
            const std::size_t eq = line.find('=');
            if (eq == std::string::npos) {
                error = path + ":" + std::to_string(no) + ": ожидается '='";
                return false;
            }
            name = line.substr(kPrefix.size(), eq - kPrefix.size());
            value = unquote(line.substr(eq + 1));
        }
        if (renames) {
            const auto it = renames->map.find(name);
            if (it != renames->map.end()) {
                if (renames->inversions.count(name) && (value == "y" || value == "n")) value = value == "y" ? "n" : "y";
                name = it->second;
            }
        }
        values[name] = value;
    }
    return true;
}

std::string cmake_include(const Database& db, const Values& values, const std::string& heading, const Renames* renames) {
    std::string out = heading;
    std::vector<std::string> list;
    std::string deprecated;
    std::map<std::string, std::vector<std::string>> reverse;
    if (renames) {
        for (const auto& [dep, target] : renames->pairs) reverse[target].push_back(dep);
    }
    for (std::size_t i = 0; i < db.symbols.size(); ++i) {
        const Symbol& s = db.symbols[i];
        if (!values.written[i]) continue;
        const std::string& v = values.values[i];
        std::string val;
        switch (s.type) {
            case Type::Bool:
            case Type::Tristate:
                val = v == "n" ? "" : v;
                break;
            case Type::String:
                val = escape(v);
                break;
            case Type::Hex: {
                const unsigned long long n = std::strtoull(v.c_str(), nullptr, 16);
                char buf[32];
                std::snprintf(buf, sizeof buf, "0x%llx", n);
                val = buf;
                break;
            }
            default:
                val = v;
                break;
        }
        out += "set(CONFIG_" + s.name + " \"" + val + "\")\n";
        list.push_back("CONFIG_" + s.name);
        const auto it = reverse.find(s.name);
        if (it == reverse.end()) continue;
        for (const std::string& dep : it->second) {
            std::string dval = val;
            if (renames->inversions.count(dep) && (s.type == Type::Bool || s.type == Type::Tristate)) {
                dval = val.empty() ? "y" : "";
            }
            deprecated += "set(CONFIG_" + dep + " \"" + dval + "\")\n";
            list.push_back("CONFIG_" + dep);
        }
    }
    std::string joined;
    for (std::size_t i = 0; i < list.size(); ++i) joined += (i ? ";" : "") + list[i];
    out += "set(CONFIGS_LIST " + joined + ")";
    if (!deprecated.empty()) out += "\n# List of deprecated options for backward compatibility\n" + deprecated;
    return out;
}

std::string json_values(const Database& db, const Values& values) {
    std::map<std::string, std::string> entries;
    for (std::size_t i = 0; i < db.symbols.size(); ++i) {
        const Symbol& s = db.symbols[i];
        if (!values.written[i]) continue;
        const std::string& v = values.values[i];
        std::string j;
        switch (s.type) {
            case Type::Bool:
            case Type::Tristate:
                j = v == "n" ? "false" : "true";
                break;
            case Type::Hex: {
                const unsigned long long n = std::strtoull(v.c_str(), nullptr, 16);
                j = std::to_string(n);
                break;
            }
            case Type::Int:
                j = v.empty() ? "null" : std::to_string(std::strtoll(v.c_str(), nullptr, 10));
                break;
            case Type::Float:
                j = v.empty() ? "null" : v;
                break;
            default: {
                j = "\"";
                for (char c : v) {
                    if (c == '"' || c == '\\') j += '\\';
                    j += c;
                }
                j += "\"";
                break;
            }
        }
        entries[s.name] = j;
    }
    std::string out = "{";
    bool first = true;
    for (const auto& [name, j] : entries) {
        out += (first ? "\n" : ",\n");
        out += "    \"" + name + "\": " + j;
        first = false;
    }
    out += first ? "}" : "\n}";
    return out;
}

} // namespace kconfig
