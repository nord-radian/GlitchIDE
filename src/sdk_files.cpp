#include "sdk_files.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

#include "glob.hpp"
#include "json.hpp"

namespace fs = std::filesystem;

namespace sdk_files {

namespace {

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string parent_of(const std::string& rel) {
    const auto slash = rel.rfind('/');
    return slash == std::string::npos ? std::string() : rel.substr(0, slash);
}

std::string base_of(const std::string& rel) {
    const auto slash = rel.rfind('/');
    return slash == std::string::npos ? rel : rel.substr(slash + 1);
}

// Children of one folder of the virtual tree (`folder` is SDK-relative, "" is the SDK root):
// folders first, names sorted without case, like project::scan.
void emit(const std::set<std::string>& dirs, const std::set<std::string>& leaves, const std::string& folder,
          int depth, std::vector<project::Entry>& out) {
    struct Child {
        std::string rel;
        bool dir = false;
    };
    std::vector<Child> children;
    for (const std::string& d : dirs) {
        if (parent_of(d) == folder) children.push_back(Child{d, true});
    }
    for (const std::string& f : leaves) {
        if (parent_of(f) == folder) children.push_back(Child{f, false});
    }
    std::sort(children.begin(), children.end(), [](const Child& a, const Child& b) {
        if (a.dir != b.dir) return a.dir;
        return lower(base_of(a.rel)) < lower(base_of(b.rel));
    });
    for (const Child& c : children) {
        project::Entry e;
        e.rel = "sdk/" + c.rel;
        e.name = base_of(c.rel);
        e.depth = depth;
        e.dir = c.dir;
        e.vendor = true;
        out.push_back(e);
        if (c.dir) emit(dirs, leaves, c.rel, depth + 1, out);
    }
}

std::string json_string(const std::string& s) {
    std::string out = "\"";
    for (const char c : s) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (static_cast<unsigned char>(c) < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(static_cast<unsigned char>(c)));
            out += buf;
        } else {
            out += c;
        }
    }
    return out + "\"";
}

// Paths copied so far, from origin.json. False when the file exists but cannot be read.
bool copies_of(const fs::path& origin, std::vector<std::string>& copies) {
    std::ifstream in(origin, std::ios::binary);
    if (!in) return true;
    std::stringstream text;
    text << in.rdbuf();
    json::Value v;
    std::string error;
    if (!json::parse(text.str(), v, error)) return false;
    copies = v.list("copies");
    return true;
}

} // namespace

std::vector<File> list(const target::Target& t, const std::string& sdk_root) {
    std::vector<File> out;
    // The ESP-IDF tree is huge and its build owns it, so it is not shown in the virtual SDK folder.
    if (t.engine == "esp-idf") return out;
    std::error_code ec;
    if (sdk_root.empty() || !fs::is_directory(fs::u8path(sdk_root), ec)) return out;
    const fs::path root = fs::u8path(sdk_root);

    std::map<std::string, bool> found; // rel -> header
    for (const std::string& pattern : t.sources) {
        for (const std::string& rel : glob::expand(sdk_root, pattern)) {
            if (rel != t.app_main) found.emplace(rel, false);
        }
    }
    for (const std::string& dir : t.include_dirs) {
        std::error_code walk_ec;
        fs::recursive_directory_iterator it(root / fs::u8path(dir), fs::directory_options::skip_permission_denied,
                                            walk_ec);
        const fs::recursive_directory_iterator end;
        for (; !walk_ec && it != end; it.increment(walk_ec)) {
            std::error_code entry_ec;
            if (!it->is_regular_file(entry_ec) || it->path().extension() != ".h") continue;
            found[fs::relative(it->path(), root, entry_ec).generic_string()] = true;
        }
    }
    for (const auto& [rel, header] : found) out.push_back(File{rel, header});
    return out;
}

std::vector<project::Entry> tree_entries(const std::vector<File>& files) {
    std::vector<project::Entry> out;
    if (files.empty()) return out;
    std::set<std::string> dirs;
    std::set<std::string> leaves;
    for (const File& f : files) {
        leaves.insert(f.rel);
        for (auto slash = f.rel.find('/'); slash != std::string::npos; slash = f.rel.find('/', slash + 1)) {
            dirs.insert(f.rel.substr(0, slash));
        }
    }
    project::Entry root;
    root.rel = "sdk";
    root.name = "SDK";
    root.depth = 0;
    root.dir = true;
    root.vendor = true;
    out.push_back(root);
    emit(dirs, leaves, "", 1, out);
    return out;
}

bool copy_to_project(const std::string& project_dir, const std::string& sdk_root, const std::string& rel,
                     const target::Target& t, std::string& copy, std::string& error) {
    std::error_code ec;
    const fs::path project = fs::u8path(project_dir);
    const fs::path src = fs::u8path(sdk_root) / fs::u8path(rel);
    const fs::path dst = project / "sdk" / fs::u8path(rel);
    copy = dst.u8string();
    if (!fs::is_regular_file(src, ec)) {
        error = "нет файла SDK: " + rel;
        return false;
    }
    if (fs::exists(dst, ec)) return true;

    const fs::path origin = project / ".glitch" / "origin.json";
    std::vector<std::string> copies;
    if (!copies_of(origin, copies)) {
        error = "origin.json не читается, файл не скопирован: " + origin.u8string();
        return false;
    }
    if (std::find(copies.begin(), copies.end(), rel) == copies.end()) copies.push_back(rel);
    std::sort(copies.begin(), copies.end());

    fs::create_directories(dst.parent_path(), ec);
    if (ec) {
        error = "не создана папка для копии: " + ec.message();
        return false;
    }
    fs::copy_file(src, dst, fs::copy_options::skip_existing, ec);
    if (ec) {
        error = "не скопирован «" + rel + "»: " + ec.message();
        return false;
    }

    fs::create_directories(origin.parent_path(), ec);
    std::ofstream out(origin, std::ios::binary | std::ios::trunc);
    out << "{\n  \"target\": " << json_string(t.name) << ",\n  \"sdk_root\": " << json_string(sdk_root)
        << ",\n  \"rev\": " << json_string(t.sdk.rev) << ",\n  \"commit\": " << json_string(t.sdk.commit)
        << ",\n  \"copies\": [";
    for (std::size_t i = 0; i < copies.size(); ++i) out << (i ? ",\n    " : "\n    ") << json_string(copies[i]);
    out << (copies.empty() ? "" : "\n  ") << "]\n}\n";
    if (!out) {
        error = "не записан origin.json";
        return false;
    }
    return true;
}

bool is_sdk_rel(const std::string& rel) {
    return rel == "sdk" || rel.rfind("sdk/", 0) == 0;
}

} // namespace sdk_files
