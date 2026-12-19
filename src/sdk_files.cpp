#include "sdk_files.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

#include "sdk_sources.hpp"
#include "json.hpp"
#include "job.hpp"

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
    for (const auto& rel : sources(t, sdk_root, true)) found.emplace(rel, false);
    for (const std::string& dir : t.include_dirs) {
        std::error_code walk_ec;
        fs::recursive_directory_iterator it(root / fs::u8path(dir), fs::directory_options::skip_permission_denied,
                                            walk_ec);
        const fs::recursive_directory_iterator end;
        for (; !walk_ec && it != end; it.increment(walk_ec)) {
            std::error_code entry_ec;
            if (!it->is_regular_file(entry_ec)) continue;
            const auto ext = lower(it->path().extension().u8string());
            if (ext != ".h" && ext != ".hpp" && ext != ".hh" && ext != ".inc" && ext != ".inl") continue;
            found[it->path().lexically_normal().lexically_relative(root.lexically_normal()).generic_u8string()] = true;
        }
    }
    for (const auto& [rel, header] : found) out.push_back(File{rel, header});
    return out;
}

bool install(const target::Target& t, const std::string& cache, const std::string& target_dir,
             const std::string& project_dir, std::string& error) {
    auto fail = [&](const std::string& message) {
        error = "Локальный SDK " + t.name + ": " + message;
        return false;
    };
    if (!project::valid_name(t.name) || project_dir.empty())
        return fail("неподдерживаемая цель");
    const auto parent = fs::u8path(project_dir) / "sdk";
    const auto dest = parent / fs::u8path(t.name);
    std::error_code ec;
    if (fs::is_symlink(parent, ec) || fs::is_symlink(dest, ec)) return fail("папка SDK является ссылкой");
    if (fs::exists(dest, ec)) {
        if (fs::is_regular_file(dest / "sdk.lock", ec)) return true;
        return fail("папка уже существует без sdk.lock, файлы оставлены без изменений");
    }
    const auto root = fs::u8path(cache);
    if (cache.empty() || !fs::is_directory(root, ec)) return fail("не найден исходный SDK");
    std::map<std::string, fs::path> inputs;
    if (t.engine == "esp-idf") {
        inputs["Kconfig"] = root / "Kconfig";
        for (const auto* name : {"sdkconfig.rename", "LICENSE", "CMakeLists.txt"})
            if (fs::is_regular_file(root / name, ec)) inputs[name] = root / name;
        const auto components = root / "components";
        if (!fs::is_directory(components, ec) || fs::is_symlink(components, ec))
            return fail("нет папки components");
        const auto relative = fs::weakly_canonical(parent, ec).lexically_relative(fs::weakly_canonical(components, ec));
        if (ec || (!relative.empty() && *relative.begin() != "..")) return fail("проект внутри components");
        fs::recursive_directory_iterator it(components, ec), end;
        for (; !ec && it != end; it.increment(ec)) {
            if (job::stop_requested()) return fail("отменено");
            const auto& path = it->path();
            if (path.filename() == ".git") { it.disable_recursion_pending(); continue; }
            if (it->is_symlink(ec)) return fail("ссылка в SDK: " + path.u8string());
            if (ec) break;
            if (it->is_regular_file(ec))
                inputs[path.lexically_relative(root).generic_u8string()] = path;
            if (ec) break;
        }
        if (ec) return fail(ec.message());
        if (!inputs.count("components/bootloader/subproject/CMakeLists.txt"))
            return fail("отсутствует загрузчик ESP-IDF");
    } else {
        for (const auto& file : list(t, cache)) inputs[file.rel] = root / fs::u8path(file.rel);
        for (const auto& pattern : t.sources) {
            if (pattern != t.app_main && pattern.find_first_of("*?") == std::string::npos && !inputs.count(pattern))
                return fail("не найден исходник " + pattern);
        }
        if (!t.linker_script.empty()) {
            auto script = root / fs::u8path(t.linker_script);
            if (!fs::is_regular_file(script, ec) && !target_dir.empty())
                script = fs::u8path(target_dir) / fs::u8path(t.linker_script);
            inputs[t.linker_script] = script;
        }
    }
    if (inputs.empty()) return fail("нет файлов для копирования");
    fs::create_directories(parent, ec);
    if (ec) return fail(ec.message());
    const auto stage = parent / (".install-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(stage, ec)) return fail("не создана временная папка: " + ec.message());
    struct Cleanup {
        fs::path path;
        ~Cleanup() { std::error_code ignored; fs::remove_all(path, ignored); }
    } cleanup{stage};
    for (const auto& [rel, input] : inputs) {
        if (job::stop_requested()) return fail("отменено");
        const auto path = fs::u8path(rel);
        if (path.has_root_path() || std::find(path.begin(), path.end(), "..") != path.end() || rel == "sdk.lock")
            return fail("недопустимый путь " + rel);
        const auto output = stage / path;
        fs::create_directories(output.parent_path(), ec);
        if (!ec) fs::copy_file(input, output, ec);
        if (!ec) fs::permissions(output, fs::perms::owner_write, fs::perm_options::add, ec);
        if (ec) return fail(rel + ": " + ec.message());
    }
    std::ofstream lock(stage / "sdk.lock", std::ios::binary);
    lock << "{\n  \"target\": " << json_string(t.name) << ",\n  \"url\": " << json_string(t.sdk.url)
         << ",\n  \"rev\": " << json_string(t.sdk.rev) << ",\n  \"commit\": " << json_string(t.sdk.commit)
         << ",\n  \"sha256\": " << json_string(t.sdk.sha256) << "\n}\n";
    lock.close();
    if (!lock) return fail("не удалось записать sdk.lock");
    if (job::stop_requested()) return fail("отменено");
    fs::rename(stage, dest, ec);
    if (ec) return fail(ec.message());
    return true;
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
