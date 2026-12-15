#include "glob.hpp"

#include <algorithm>
#include <filesystem>

namespace fs = std::filesystem;

namespace glob {

namespace {

bool wild(const std::string& pat, const std::string& name) {
    std::size_t p = 0, n = 0, star = std::string::npos, mark = 0;
    while (n < name.size()) {
        if (p < pat.size() && (pat[p] == '?' || pat[p] == name[n])) {
            ++p;
            ++n;
        } else if (p < pat.size() && pat[p] == '*') {
            star = p++;
            mark = n;
        } else if (star != std::string::npos) {
            p = star + 1;
            n = ++mark;
        } else {
            return false;
        }
    }
    while (p < pat.size() && pat[p] == '*') ++p;
    return p == pat.size();
}

void walk(const fs::path& dir, const std::vector<std::string>& parts, std::size_t idx,
          const std::string& rel, std::vector<std::string>& out) {
    if (idx >= parts.size()) return;
    const std::string& part = parts[idx];
    const bool last = idx + 1 == parts.size();
    std::error_code ec;

    if (part == "**") {
        if (!last) walk(dir, parts, idx + 1, rel, out);
        for (const auto& entry : fs::directory_iterator(dir, ec)) {
            std::error_code e2;
            const std::string name = entry.path().filename().u8string();
            if (entry.is_directory(e2) && !name.empty() && name[0] != '.') {
                walk(entry.path(), parts, idx, rel.empty() ? name : rel + "/" + name, out);
            }
        }
        return;
    }

    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        std::error_code e2;
        const std::string name = entry.path().filename().u8string();
        if (!wild(part, name)) continue;
        const std::string r = rel.empty() ? name : rel + "/" + name;
        if (last) {
            if (entry.is_regular_file(e2)) out.push_back(r);
        } else if (entry.is_directory(e2)) {
            walk(entry.path(), parts, idx + 1, r, out);
        }
    }
}

} // namespace

std::vector<std::string> expand(const std::string& root, const std::string& pattern) {
    std::vector<std::string> parts;
    std::string cur;
    for (char c : pattern) {
        if (c == '/') {
            if (!cur.empty()) parts.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) parts.push_back(cur);

    std::vector<std::string> out;
    if (!parts.empty()) walk(fs::u8path(root), parts, 0, {}, out);
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

} // namespace glob
