#include "project.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace project {

namespace {

bool hidden(const std::string& name) {
    return !name.empty() && name[0] == '.';
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

fs::path full(const std::string& dir, const std::string& rel) {
    return fs::u8path(dir) / fs::u8path(rel);
}

struct Child {
    std::string name;
    bool dir = false;
};

void scan_into(const fs::path& dir, const std::string& prefix, int depth, std::vector<Entry>& out) {
    std::vector<Child> children;
    std::error_code ec;
    fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec);
    for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
        const fs::directory_entry& e = *it;
        const std::string name = e.path().filename().u8string();
        if (hidden(name) || (depth == 0 && name == "build")) continue;
        if (depth == 0 && name == "sdk") {
            Info info;
            std::string error;
            if (!read(dir.u8string(), info, error) || !info.local_sdk) continue;
        }
        std::error_code entry_ec;
        if (e.is_symlink(entry_ec)) continue;
        if (e.is_directory(entry_ec)) {
            children.push_back(Child{name, true});
        } else if (e.is_regular_file(entry_ec)) {
            children.push_back(Child{name, false});
        }
    }
    std::sort(children.begin(), children.end(), [](const Child& a, const Child& b) {
        if (a.dir != b.dir) return a.dir;
        return lower(a.name) < lower(b.name);
    });
    for (const Child& c : children) {
        Entry e;
        e.name = c.name;
        e.rel = prefix.empty() ? c.name : prefix + "/" + c.name;
        e.depth = depth;
        e.dir = c.dir;
        out.push_back(e);
        if (c.dir) scan_into(dir / fs::u8path(c.name), e.rel, depth + 1, out);
    }
}

std::string trim(const std::string& s) {
    const char* ws = " \t\r\n";
    const auto b = s.find_first_not_of(ws);
    if (b == std::string::npos) return {};
    const auto e = s.find_last_not_of(ws);
    return s.substr(b, e - b + 1);
}

std::string ini_path(const std::string& dir) {
    return (fs::u8path(dir) / "project.ini").u8string();
}

} // namespace

bool read(const std::string& dir, Info& out, std::string& error) {
    std::ifstream in(fs::u8path(ini_path(dir)));
    if (!in) {
        error = "В папке нет project.ini: " + dir;
        return false;
    }
    Info info;
    info.dir = dir;
    std::string section;
    std::string line;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (line.front() == '[') {
            const auto close = line.find(']');
            section = trim(line.substr(1, close == std::string::npos ? std::string::npos : close - 1));
            continue;
        }
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = trim(line.substr(0, eq));
        const std::string value = trim(line.substr(eq + 1));
        if (section == "project") {
            if (key == "name") info.name = value;
            else if (key == "target") info.target = value;
            else if (key == "sdk") info.local_sdk = value == "local";
            else if (key == "linker") info.linker = value;
            else if (key == "env") info.env = value;
        } else if (section.rfind("env:", 0) == 0) {
            const std::string env_name = trim(section.substr(4));
            if (env_name.empty()) continue;
            BuildEnv& e = info.envs[env_name];
            if (key == "opt") e.opt = value;
            else if (key == "defines") e.defines = value;
            else if (key == "cflags") e.cflags = value;
            else if (key == "ldflags") e.ldflags = value;
        }
    }
    if (info.target.empty()) {
        error = "В project.ini не указана цель (target)";
        return false;
    }
    if (info.name.empty()) info.name = fs::u8path(dir).filename().u8string();
    if (info.env.empty()) info.env = "debug";
    out = info;
    return true;
}

bool write(const Info& info, std::string& error) {
    std::ofstream out(fs::u8path(ini_path(info.dir)), std::ios::trunc);
    if (!out) {
        error = "Не удалось записать project.ini";
        return false;
    }
    const std::string env = info.env.empty() ? "debug" : info.env;
    out << "[project]\nname = " << info.name << "\ntarget = " << info.target << "\n";
    out << "env = " << env << "\n";
    if (info.local_sdk) out << "sdk = local\n";
    if (!info.linker.empty()) out << "linker = " << info.linker << "\n";

    auto write_env = [&](const std::string& name) {
        auto it = info.envs.find(name);
        out << "\n[env:" << name << "]\n";
        const BuildEnv e = (it == info.envs.end()) ? BuildEnv{} : it->second;
        out << "opt = " << e.opt << "\n";
        out << "defines = " << e.defines << "\n";
        out << "cflags = " << e.cflags << "\n";
        out << "ldflags = " << e.ldflags << "\n";
    };
    // Always write debug/release; keep any custom envs after them.
    write_env("debug");
    write_env("release");
    for (const auto& kv : info.envs) {
        if (kv.first == "debug" || kv.first == "release") continue;
        write_env(kv.first);
    }
    return static_cast<bool>(out);
}

BuildEnv env_settings(const Info& info, const std::string& env_name, const BuildEnv& base) {
    BuildEnv out = base;
    const auto it = info.envs.find(env_name);
    if (it == info.envs.end()) return out;
    const BuildEnv& e = it->second;
    if (!e.opt.empty()) out.opt = e.opt;
    if (!e.defines.empty()) out.defines = e.defines;
    if (!e.cflags.empty()) out.cflags = e.cflags;
    if (!e.ldflags.empty()) out.ldflags = e.ldflags;
    return out;
}

std::vector<Entry> scan(const std::string& dir) {
    std::vector<Entry> out;
    scan_into(fs::u8path(dir), "", 0, out);
    return out;
}

bool make_folders(const std::string& dir, std::string& error) {
    for (const char* name : {"include", "lib"}) {
        std::error_code ec;
        fs::create_directories(full(dir, name), ec);
        if (ec) {
            error = std::string("не создана папка ") + name + ": " + ec.message();
            return false;
        }
    }
    return true;
}

bool valid_name(const std::string& name) {
    if (name.empty() || name == "." || name == "..") return false;
    if (name.front() == ' ' || name.back() == ' ') return false;
    for (const char c : name) {
        if (static_cast<unsigned char>(c) < 0x20 || std::strchr("/\\:*?\"<>|", c) != nullptr) return false;
    }
    return true;
}

bool locked(const std::string& rel) {
    return rel == "project.ini";
}

bool create_file(const std::string& dir, const std::string& rel, std::string& error) {
    const fs::path p = full(dir, rel);
    std::error_code ec;
    if (fs::exists(p, ec)) {
        error = "Уже есть «" + rel + "»";
        return false;
    }
    fs::create_directories(p.parent_path(), ec);
    if (ec) {
        error = "Не создана папка: " + ec.message();
        return false;
    }
    std::ofstream out(p, std::ios::binary);
    if (!out) {
        error = "Не создан файл «" + rel + "»";
        return false;
    }
    return true;
}

bool create_dir(const std::string& dir, const std::string& rel, std::string& error) {
    const fs::path p = full(dir, rel);
    std::error_code ec;
    if (fs::exists(p, ec)) {
        error = "Уже есть «" + rel + "»";
        return false;
    }
    fs::create_directories(p, ec);
    if (ec) {
        error = "Не создана папка «" + rel + "»: " + ec.message();
        return false;
    }
    return true;
}

bool move_entry(const std::string& dir, const std::string& from, const std::string& to, std::string& error) {
    if (from.empty() || locked(from)) {
        error = "project.ini нельзя переименовать или переместить";
        return false;
    }
    if (to == from) return true;
    if (to.rfind(from + "/", 0) == 0) {
        error = "Папку нельзя переместить в саму себя";
        return false;
    }
    const fs::path src = full(dir, from);
    const fs::path dst = full(dir, to);
    std::error_code ec;
    if (!fs::exists(src, ec)) {
        error = "Нет «" + from + "»";
        return false;
    }
    if (fs::exists(dst, ec)) {
        error = "Уже есть «" + to + "»";
        return false;
    }
    fs::create_directories(dst.parent_path(), ec);
    if (ec) {
        error = "Не создана папка: " + ec.message();
        return false;
    }
    fs::rename(src, dst, ec);
    if (ec) {
        error = "Не перемещено: " + ec.message();
        return false;
    }
    return true;
}

bool remove_entry(const std::string& dir, const std::string& rel, std::string& error) {
    if (rel.empty() || locked(rel)) {
        error = "project.ini нельзя удалить";
        return false;
    }
    std::error_code ec;
    fs::remove_all(full(dir, rel), ec);
    if (ec) {
        error = "Не удалено: " + ec.message();
        return false;
    }
    return true;
}

} // namespace project
