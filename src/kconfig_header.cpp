#include "kconfig_header.hpp"

#include <cctype>
#include <fstream>

namespace kconfig {

namespace {

const std::string kPrefix = "CONFIG_";

std::string escape(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '\\' || c == '"') out += '\\';
        out += c;
    }
    return out;
}

bool is_name_char(char c, bool upper_only) {
    if (upper_only) return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

// Reads "CONFIG_NAME" at `pos`; returns the name without the prefix, empty when there is none.
std::string read_option(const std::string& line, std::size_t& pos, bool upper_only) {
    if (line.compare(pos, kPrefix.size(), kPrefix) != 0) return {};
    std::size_t end = pos + kPrefix.size();
    while (end < line.size() && is_name_char(line[end], upper_only)) ++end;
    if (end == pos + kPrefix.size()) return {};
    const std::string name = line.substr(pos + kPrefix.size(), end - pos - kPrefix.size());
    pos = end;
    return name;
}

} // namespace

bool load_renames(const std::vector<std::string>& paths, Renames& out, std::string& error) {
    for (const std::string& path : paths) {
        std::ifstream in(path);
        if (!in) {
            error = "не открыт " + path;
            return false;
        }
        std::string line;
        int line_no = 0;
        while (std::getline(in, line)) {
            ++line_no;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty() || line[0] == '#') continue;
            std::size_t pos = 0;
            const std::string dep = read_option(line, pos, false);
            if (dep.empty()) {
                error = path + ":" + std::to_string(line_no) + ": синтаксическая ошибка";
                return false;
            }
            while (pos < line.size() && std::isspace(static_cast<unsigned char>(line[pos]))) ++pos;
            if (pos == 0 || pos >= line.size()) {
                error = path + ":" + std::to_string(line_no) + ": синтаксическая ошибка";
                return false;
            }
            const bool inverted = line[pos] == '!';
            if (inverted) ++pos;
            const std::string target = read_option(line, pos, true);
            if (target.empty()) {
                error = path + ":" + std::to_string(line_no) + ": синтаксическая ошибка";
                return false;
            }
            if (dep == target) {
                error = path + ":" + std::to_string(line_no) + ": новое имя совпадает со старым";
                return false;
            }
            out.map[dep] = target;
            out.pairs.emplace_back(dep, target);
            out.inversions.erase(dep);
            if (inverted) out.inversions.insert(dep);
        }
    }
    return true;
}

std::string autoconf_header(const Database& db, const Values& values, const std::string& heading,
                            const Renames* renames) {
    std::string out = heading;
    for (std::size_t i = 0; i < db.symbols.size(); ++i) {
        const Symbol& s = db.symbols[i];
        if (!values.written[i]) continue;
        const std::string& v = values.values[i];
        const std::string define = "#define " + kPrefix + s.name + " ";
        switch (s.type) {
            case Type::Bool:
            case Type::Tristate:
                if (v == "y") out += define + "1\n";
                break;
            case Type::String:
                out += define + "\"" + escape(v) + "\"\n";
                break;
            case Type::Int:
            case Type::Float:
                out += define + v + "\n";
                break;
            case Type::Hex:
                out += define + ((v.rfind("0x", 0) == 0 || v.rfind("0X", 0) == 0) ? v : "0x" + v) + "\n";
                break;
            default:
                break;
        }
    }
    if (!renames || renames->map.empty()) return out;

    // An alias is written only when the option it points to has a value (kconfiglib's _opt_defined).
    std::map<std::string, std::size_t> index;
    for (std::size_t i = 0; i < db.symbols.size(); ++i) index[db.symbols[i].name] = i;
    std::string aliases;
    for (const auto& [dep, target] : renames->map) {
        const auto it = index.find(target);
        if (it == index.end()) continue;
        const Symbol& t = db.symbols[it->second];
        const std::string& v = values.values[it->second];
        bool defined = false;
        if (t.type == Type::Bool) {
            defined = v != "n";
        } else if (t.type == Type::Int || t.type == Type::String || t.type == Type::Hex || t.type == Type::Float) {
            defined = !v.empty();
        }
        if (!defined) continue;
        aliases += "#define " + kPrefix + dep + " " + (renames->inversions.count(dep) ? "!" : "") + kPrefix + target + "\n";
    }
    if (!aliases.empty()) out += "\n/* List of deprecated options */\n" + aliases;
    return out;
}

} // namespace kconfig
