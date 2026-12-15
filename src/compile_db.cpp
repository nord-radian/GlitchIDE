#include "compile_db.hpp"

#include <fstream>

namespace compile_db {

namespace {

std::string quote(const std::string& s) {
    std::string out = "\"";
    for (const char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    static const char* const hex = "0123456789abcdef";
                    out += "\\u00";
                    out += hex[(static_cast<unsigned char>(c) >> 4) & 0xF];
                    out += hex[static_cast<unsigned char>(c) & 0xF];
                } else {
                    out += c;
                }
        }
    }
    out += '"';
    return out;
}

} // namespace

std::string to_json(const std::vector<Unit>& units) {
    std::string out = "[\n";
    for (std::size_t i = 0; i < units.size(); ++i) {
        const Unit& u = units[i];
        out += "  {\n";
        out += "    \"command\": " + quote(u.command) + ",\n";
        out += "    \"directory\": " + quote(u.directory) + ",\n";
        out += "    \"file\": " + quote(u.file) + "\n";
        out += "  }";
        if (i + 1 < units.size()) out += ',';
        out += '\n';
    }
    out += "]\n";
    return out;
}

bool write_file(const std::string& path, const std::vector<Unit>& units, std::string& error) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        error = "не удалось записать " + path;
        return false;
    }
    out << to_json(units);
    if (!out) {
        error = "не удалось записать " + path;
        return false;
    }
    return true;
}

} // namespace compile_db
