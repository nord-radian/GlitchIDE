#include "catalog.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "json.hpp"
#include "target.hpp"

namespace fs = std::filesystem;

namespace target {

namespace {

std::string escaped(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (static_cast<unsigned char>(c) < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(c));
            out += buf;
        } else {
            out += c;
        }
    }
    return out;
}

} // namespace

std::vector<IndexEntry> scan(const std::string& dir, std::vector<std::string>& problems) {
    std::vector<IndexEntry> out;
    std::error_code ec;
    std::vector<fs::path> arch_dirs;
    for (const auto& entry : fs::directory_iterator(fs::u8path(dir), ec)) {
        const std::string arch = entry.path().filename().u8string();
        if (!entry.is_directory(ec) || arch.empty() || arch[0] == '.' || arch == "devices") continue;
        arch_dirs.push_back(entry.path());
    }
    std::sort(arch_dirs.begin(), arch_dirs.end());
    for (const fs::path& arch_dir : arch_dirs) {
        std::vector<fs::path> files;
        for (const auto& entry : fs::directory_iterator(arch_dir, ec)) {
            if (entry.is_regular_file(ec) && entry.path().extension() == ".json") files.push_back(entry.path());
        }
        std::sort(files.begin(), files.end());
        for (const fs::path& file : files) {
            Target t;
            std::string error;
            const std::string rel = arch_dir.filename().u8string() + "/" + file.filename().u8string();
            if (!load(file.u8string(), t, error)) {
                problems.push_back(error);
                continue;
            }
            IndexEntry e;
            e.name = t.name;
            e.arch = arch_dir.filename().u8string();
            e.vendor = t.vendor;
            e.family = t.family;
            e.mcu = t.mcu;
            e.core = t.core;
            e.path = rel;
            out.push_back(e);
        }
    }
    return out;
}

std::string index_text(std::vector<IndexEntry> entries) {
    std::sort(entries.begin(), entries.end(), [](const IndexEntry& a, const IndexEntry& b) { return a.name < b.name; });
    std::ostringstream out;
    out << "{\n  \"targets\": [\n";
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const IndexEntry& e = entries[i];
        out << "    {\"name\": \"" << escaped(e.name) << "\", \"arch\": \"" << escaped(e.arch)
            << "\", \"vendor\": \"" << escaped(e.vendor) << "\", \"family\": \"" << escaped(e.family)
            << "\", \"mcu\": \"" << escaped(e.mcu) << "\", \"core\": \"" << escaped(e.core)
            << "\", \"path\": \"" << escaped(e.path) << "\"}" << (i + 1 < entries.size() ? "," : "") << "\n";
    }
    out << "  ]\n}\n";
    return out.str();
}

bool write_index(const std::string& dir, const std::vector<IndexEntry>& entries, std::string& error) {
    const fs::path file = fs::u8path(dir) / "index.json";
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out) {
        error = "не записан " + file.u8string();
        return false;
    }
    out << index_text(entries);
    return static_cast<bool>(out);
}

bool read_index(const std::string& dir, std::vector<IndexEntry>& out, std::string& error) {
    const fs::path file = fs::u8path(dir) / "index.json";
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        error = "нет индекса целей " + file.u8string() + " (запустите glitch-ide --build-index)";
        return false;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    json::Value root;
    if (!json::parse(ss.str(), root, error)) {
        error = file.u8string() + ": " + error;
        return false;
    }
    const json::Value* targets = root.find("targets");
    if (!targets || targets->type != json::Value::Type::Array) {
        error = file.u8string() + ": нет списка targets";
        return false;
    }
    out.clear();
    for (const json::Value& item : targets->items) {
        IndexEntry e;
        e.name = item.text("name");
        e.arch = item.text("arch");
        e.vendor = item.text("vendor");
        e.family = item.text("family");
        e.mcu = item.text("mcu");
        e.core = item.text("core");
        e.path = item.text("path");
        if (!e.name.empty()) out.push_back(e);
    }
    return true;
}

} // namespace target
