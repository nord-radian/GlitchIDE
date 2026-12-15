#include "settings.hpp"

#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace ide {

bool Settings::load() {
    std::ifstream in(fs::u8path(path_));
    if (!in) return false;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        values_[line.substr(0, eq)] = line.substr(eq + 1);
    }
    return true;
}

bool Settings::save() const {
    std::ofstream out(fs::u8path(path_), std::ios::trunc);
    if (!out) return false;
    for (const auto& [key, value] : values_) {
        out << key << '=' << value << '\n';
    }
    return static_cast<bool>(out);
}

std::string Settings::get(const std::string& key, const std::string& fallback) const {
    const auto it = values_.find(key);
    return it == values_.end() ? fallback : it->second;
}

} // namespace ide
