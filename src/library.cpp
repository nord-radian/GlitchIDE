#include "library.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>

#include "archive.hpp"
#include "download.hpp"
#include "esp_image.hpp"
#include "json.hpp"

namespace fs = std::filesystem;

namespace library {

namespace {

std::string trim(const std::string& s) {
    const char* ws = " \t\r\n";
    const auto b = s.find_first_not_of(ws);
    if (b == std::string::npos) return {};
    return s.substr(b, s.find_last_not_of(ws) - b + 1);
}

std::string hex(const std::vector<std::uint8_t>& bytes) {
    std::string out;
    char buf[3];
    for (std::uint8_t b : bytes) {
        std::snprintf(buf, sizeof buf, "%02x", b);
        out += buf;
    }
    return out;
}

bool is_dir(const fs::path& p) {
    std::error_code ec;
    return fs::is_directory(p, ec);
}

bool is_file(const fs::path& p) {
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}

fs::path weak_norm(const fs::path& p) {
    std::error_code ec;
    fs::path n = fs::weakly_canonical(p, ec);
    if (ec) n = fs::absolute(p, ec);
    if (ec) n = p;
    return n.lexically_normal();
}

bool same_path(const fs::path& a, const fs::path& b) {
    return weak_norm(a) == weak_norm(b);
}

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (const unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
                break;
        }
    }
    return out;
}

bool write_text(const fs::path& path, const std::string& text, std::string& error) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        error = "не удалось записать: " + path.u8string();
        return false;
    }
    out << text;
    if (!out.good()) {
        error = "не удалось записать: " + path.u8string();
        return false;
    }
    return true;
}

bool copy_dir_recursive(const fs::path& from, const fs::path& to, std::string& error) {
    std::error_code ec;
    fs::create_directories(to, ec);
    if (ec) {
        error = "не создана папка: " + to.u8string() + " (" + ec.message() + ")";
        return false;
    }
    fs::recursive_directory_iterator it(from, fs::directory_options::skip_permission_denied, ec);
    if (ec) {
        error = "не прочитана папка: " + from.u8string() + " (" + ec.message() + ")";
        return false;
    }
    for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const fs::path rel = fs::relative(it->path(), from, ec);
        if (ec) { error = "ошибка копирования: " + ec.message(); return false; }
        const fs::path dst = to / rel;
        std::error_code e2;
        if (it->is_directory(e2)) {
            fs::create_directories(dst, e2);
            if (e2) { error = "не создана папка: " + dst.u8string(); return false; }
        } else if (it->is_regular_file(e2)) {
            fs::create_directories(dst.parent_path(), e2);
            fs::copy_file(it->path(), dst, fs::copy_options::overwrite_existing, e2);
            if (e2) { error = "не скопирован файл: " + it->path().u8string() + " (" + e2.message() + ")"; return false; }
        } else if (it->is_symlink(e2)) {
            // Skip symlinks for safety.
        }
    }
    if (ec) {
        error = "ошибка копирования: " + ec.message();
        return false;
    }
    return true;
}

bool remove_path(const fs::path& p, std::string& error) {
    std::error_code ec;
    fs::remove_all(p, ec);
    if (ec) {
        error = "не удалось удалить: " + p.u8string() + " (" + ec.message() + ")";
        return false;
    }
    return true;
}

bool move_path(const fs::path& from, const fs::path& to, std::string& error) {
    if (!fs::exists(from)) {
        error = "не найдено: " + from.u8string();
        return false;
    }
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    ec.clear();
    fs::rename(from, to, ec);
    if (!ec) return true;
    // Cross-device or other rename failure: copy then remove.
    if (is_dir(from)) {
        if (!copy_dir_recursive(from, to, error)) return false;
        return remove_path(from, error);
    }
    fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
    if (ec) {
        error = "не удалось переместить: " + from.u8string() + " (" + ec.message() + ")";
        return false;
    }
    return remove_path(from, error);
}

fs::path make_temp_dir(const std::string& tag, std::string& error) {
    std::error_code ec;
    const fs::path base = fs::temp_directory_path(ec);
    if (ec) {
        error = "не найдена временная папка";
        return {};
    }
    const auto ticks = static_cast<long long>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    for (int i = 0; i < 100; ++i) {
        fs::path p = base / ("glitch-ide-" + tag + "-" + std::to_string(ticks) + "-" + std::to_string(i));
        if (fs::create_directories(p, ec)) return p;
    }
    error = "не создана временная папка";
    return {};
}

bool verify_sha256(const std::string& file, const std::string& expected_hex, const job::Log& log, std::string& error) {
    const std::string want = trim(expected_hex);
    if (want.empty()) return true;
    std::vector<std::uint8_t> digest;
    if (!esp::file_sha256(file, digest, error)) {
        if (error.empty()) error = "не удалось посчитать sha256";
        return false;
    }
    const std::string got = hex(digest);
    std::string want_l = want;
    for (char& c : want_l) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (got != want_l) {
        error = "контрольная сумма не совпала (ожидалось " + want_l + ", получено " + got + ")";
        log(error);
        return false;
    }
    log("sha256 ok: " + got);
    return true;
}

fs::path detect_single_root(const fs::path& unpacked) {
    std::error_code ec;
    std::vector<fs::directory_entry> entries;
    for (fs::directory_iterator it(unpacked, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        const std::string name = it->path().filename().u8string();
        if (name.empty() || name == "." || name == "..") continue;
        // ignore common junk files at archive root
        if (name == "__MACOSX" || name == ".DS_Store") continue;
        entries.push_back(*it);
    }
    if (entries.size() == 1) {
        std::error_code e2;
        if (entries[0].is_directory(e2)) return entries[0].path();
    }
    return unpacked;
}

bool place_dir(const fs::path& src, const fs::path& dst, std::string& error) {
    std::error_code ec;
    if (fs::exists(dst, ec)) {
        error = "папка уже существует: " + dst.u8string();
        return false;
    }
    fs::create_directories(dst.parent_path(), ec);
    // Prefer move, fall back to copy.
    if (!move_path(src, dst, error)) return false;
    return true;
}

Library parse_entry(const json::Value& v) {
    Library lib;
    lib.name = v.text("name");
    lib.source = v.text("source");
    lib.location = v.text("location");
    lib.version = v.text("version");
    lib.sha256 = v.text("sha256");
    const json::Value* en = v.find("enabled");
    lib.enabled = !(en && en->type == json::Value::Type::Bool && !en->boolean);
    lib.managed = true;
    return lib;
}

std::string dump_json(const std::vector<Library>& libs) {
    std::ostringstream out;
    out << "{\n  \"libraries\": [\n";
    for (std::size_t i = 0; i < libs.size(); ++i) {
        const Library& l = libs[i];
        out << "    {\n";
        out << "      \"name\": \"" << json_escape(l.name) << "\",\n";
        out << "      \"source\": \"" << json_escape(l.source) << "\",\n";
        out << "      \"location\": \"" << json_escape(l.location) << "\",\n";
        out << "      \"version\": \"" << json_escape(l.version) << "\",\n";
        out << "      \"sha256\": \"" << json_escape(l.sha256) << "\",\n";
        out << "      \"enabled\": " << (l.enabled ? "true" : "false") << "\n";
        out << "    }";
        if (i + 1 < libs.size()) out << ',';
        out << "\n";
    }
    out << "  ]\n}\n";
    return out.str();
}

bool ensure_lib_layout(const std::string& project_dir, std::string& error) {
    std::error_code ec;
    fs::create_directories(fs::u8path(project_dir) / "lib", ec);
    if (ec) {
        error = "не создана папка lib: " + ec.message();
        return false;
    }
    return true;
}

void mark_presence(const std::string& project_dir, Library& lib) {
    const fs::path on = fs::u8path(lib_dir(project_dir, lib.name));
    const fs::path off = fs::u8path(disabled_dir(project_dir, lib.name));
    const bool has_on = is_dir(on);
    const bool has_off = is_dir(off);
    lib.missing = !(has_on || has_off);
    if (has_off && !has_on) lib.enabled = false;
    else if (has_on) lib.enabled = lib.enabled; // keep metadata
}

} // namespace

std::string libraries_path(const std::string& project_dir) {
    return (fs::u8path(project_dir) / "libraries.json").u8string();
}

bool valid_name(const std::string& name) {
    if (name.empty() || name.size() > 80) return false;
    if (name == "." || name == "..") return false;
    for (unsigned char c : name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                        c == '_' || c == '-' || c == '.';
        if (!ok) return false;
    }
    if (name.front() == '.') return false;
    return true;
}

std::string normalize_name(const std::string& name) {
    std::string out = trim(name);
    // Replace spaces with '-'
    for (char& c : out) {
        if (c == ' ') c = '-';
    }
    return out;
}

std::string short_sha256(const std::string& sha256, std::size_t n) {
    const std::string t = trim(sha256);
    if (t.empty()) return {};
    if (t.size() <= n) return t;
    return t.substr(0, n);
}

std::string file_sha256_hex(const std::string& path, std::string& error) {
    std::vector<std::uint8_t> digest;
    if (!esp::file_sha256(path, digest, error)) return {};
    return hex(digest);
}

const Library* find(const std::vector<Library>& libs, const std::string& name) {
    for (const auto& l : libs) if (l.name == name) return &l;
    return nullptr;
}

Library* find(std::vector<Library>& libs, const std::string& name) {
    for (auto& l : libs) if (l.name == name) return &l;
    return nullptr;
}

void upsert(std::vector<Library>& libs, const Library& lib) {
    if (Library* existing = find(libs, lib.name)) {
        *existing = lib;
        return;
    }
    libs.push_back(lib);
}

bool remove_metadata(std::vector<Library>& libs, const std::string& name) {
    const auto before = libs.size();
    libs.erase(std::remove_if(libs.begin(), libs.end(), [&](const Library& l) { return l.name == name; }), libs.end());
    return libs.size() != before;
}

std::string lib_dir(const std::string& project_dir, const std::string& name) {
    return (fs::u8path(project_dir) / "lib" / fs::u8path(name)).u8string();
}

std::string disabled_dir(const std::string& project_dir, const std::string& name) {
    return (fs::u8path(project_dir) / "lib" / ".disabled" / fs::u8path(name)).u8string();
}

bool load(const std::string& project_dir, std::vector<Library>& out, std::string& error) {
    out.clear();
    const fs::path path = fs::u8path(libraries_path(project_dir));
    if (!is_file(path)) return true;
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "не удалось прочитать: " + path.u8string();
        return false;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    json::Value root;
    if (!json::parse(ss.str(), root, error)) {
        error = path.u8string() + ": " + error;
        return false;
    }
    const json::Value* arr = root.find("libraries");
    if (!arr || arr->type != json::Value::Type::Array) return true;
    for (const json::Value& item : arr->items) {
        if (item.type != json::Value::Type::Object) continue;
        Library lib = parse_entry(item);
        if (lib.name.empty()) continue;
        out.push_back(std::move(lib));
    }
    return true;
}

bool save(const std::string& project_dir, const std::vector<Library>& libs, std::string& error) {
    return write_text(fs::u8path(libraries_path(project_dir)), dump_json(libs), error);
}

std::vector<Library> list(const std::string& project_dir, std::string& error) {
    std::vector<Library> libs;
    std::string load_err;
    if (!load(project_dir, libs, load_err)) {
        error = load_err;
        // continue with empty metadata, still show dirs
        libs.clear();
    }
    for (auto& lib : libs) mark_presence(project_dir, lib);

    auto add_unmanaged = [&](const fs::path& dir, bool enabled) {
        std::error_code ec;
        if (!is_dir(dir)) return;
        for (fs::directory_iterator it(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
            std::error_code e2;
            if (!it->is_directory(e2)) continue;
            const std::string name = it->path().filename().u8string();
            if (name.empty() || name[0] == '.') continue;
            if (find(libs, name)) continue;
            Library lib;
            lib.name = name;
            lib.source = "local";
            lib.location = (fs::u8path("lib") / (enabled ? fs::path() : fs::path(".disabled")) / name).lexically_normal().u8string();
            lib.enabled = enabled;
            lib.managed = false;
            lib.missing = false;
            libs.push_back(std::move(lib));
        }
    };
    add_unmanaged(fs::u8path(project_dir) / "lib", true);
    add_unmanaged(fs::u8path(project_dir) / "lib" / ".disabled", false);
    return libs;
}

namespace {


} // namespace

int install_local(const std::string& project_dir, const InstallOptions& opt, const job::Log& log, std::string& error) {
    if (!valid_name(opt.name)) {
        error = "недопустимое имя библиотеки: " + opt.name;
        return 1;
    }
    if (!ensure_lib_layout(project_dir, error)) return 1;
    const fs::path src = fs::u8path(opt.location);
    if (!is_dir(src)) {
        error = "папка не найдена: " + opt.location;
        return 1;
    }
    const fs::path dst = fs::u8path(opt.enabled ? lib_dir(project_dir, opt.name) : disabled_dir(project_dir, opt.name));
    const fs::path other = fs::u8path(opt.enabled ? disabled_dir(project_dir, opt.name) : lib_dir(project_dir, opt.name));
    std::error_code ec;

    // If source is already inside the target location — just record metadata.
    if (same_path(src, dst)) {
        std::vector<Library> libs;
        if (!load(project_dir, libs, error)) return 1;
        Library lib;
        lib.name = opt.name;
        lib.source = "local";
        lib.location = opt.location;
        lib.version = trim(opt.version);
        lib.sha256 = trim(opt.sha256);
        lib.enabled = opt.enabled;
        lib.managed = true;
        upsert(libs, lib);
        if (!save(project_dir, libs, error)) return 1;
        log("библиотека записана: " + opt.name);
        return 0;
    }

    if (fs::exists(other, ec)) {
        if (!opt.replace) {
            error = "библиотека уже существует: " + other.u8string();
            return 1;
        }
        if (!remove_path(other, error)) return 1;
    }

    if (fs::exists(dst, ec)) {
        if (!opt.replace) {
            error = "библиотека уже существует: " + dst.u8string();
            return 1;
        }
        // Replace contents atomically-ish: stage copy then swap.
        std::string tmp_err;
        fs::path tmp = make_temp_dir("libcopy", tmp_err);
        if (tmp.empty()) { error = tmp_err; return 1; }
        const fs::path staged = tmp / fs::u8path(opt.name);
        if (!copy_dir_recursive(src, staged, error)) {
            std::error_code e2; fs::remove_all(tmp, e2);
            return 1;
        }
        if (!remove_path(dst, error)) { std::error_code e2; fs::remove_all(tmp, e2); return 1; }
        if (!place_dir(staged, dst, error)) {
            std::error_code e2; fs::remove_all(tmp, e2);
            return 1;
        }
        std::error_code e2; fs::remove_all(tmp, e2);
    } else {
        std::string tmp_err;
        fs::path tmp = make_temp_dir("libcopy", tmp_err);
        if (tmp.empty()) { error = tmp_err; return 1; }
        const fs::path staged = tmp / fs::u8path(opt.name);
        if (!copy_dir_recursive(src, staged, error)) {
            std::error_code e2; fs::remove_all(tmp, e2);
            return 1;
        }
        if (!place_dir(staged, dst, error)) {
            std::error_code e2; fs::remove_all(tmp, e2);
            return 1;
        }
        std::error_code e2; fs::remove_all(tmp, e2);
    }

    std::vector<Library> libs;
    if (!load(project_dir, libs, error)) return 1;
    Library lib;
    lib.name = opt.name;
    lib.source = "local";
    lib.location = opt.location;
    lib.version = trim(opt.version);
    lib.sha256 = trim(opt.sha256);
    lib.enabled = opt.enabled;
    lib.managed = true;
    upsert(libs, lib);
    if (!save(project_dir, libs, error)) return 1;
    log("библиотека установлена: " + opt.name);
    return 0;
}

int install_zip_file(const std::string& project_dir, const InstallOptions& opt, const job::Log& log, std::string& error) {
    if (!valid_name(opt.name)) {
        error = "недопустимое имя библиотеки: " + opt.name;
        return 1;
    }
    if (!is_file(fs::u8path(opt.location))) {
        error = "zip-файл не найден: " + opt.location;
        return 1;
    }
    if (!verify_sha256(opt.location, opt.sha256, log, error)) return 1;
    if (!ensure_lib_layout(project_dir, error)) return 1;

    std::string tmp_err;
    const fs::path tmp = make_temp_dir("libzip", tmp_err);
    if (tmp.empty()) { error = tmp_err; return 1; }
    const fs::path unpacked = tmp / "unpacked";
    std::error_code ec;
    fs::create_directories(unpacked, ec);

    log("распаковка " + opt.location);
    if (!archive::unpack_zip(opt.location, unpacked.u8string(), log)) {
        fs::remove_all(tmp, ec);
        error = "не удалось распаковать zip: " + opt.location;
        return 1;
    }
    const fs::path src_dir = detect_single_root(unpacked);
    fs::path staged = tmp / "staged" / fs::u8path(opt.name);
    fs::create_directories(staged.parent_path(), ec);
    if (same_path(src_dir, unpacked)) {
        if (!copy_dir_recursive(unpacked, staged, error)) {
            fs::remove_all(tmp, ec);
            return 1;
        }
    } else {
        if (!copy_dir_recursive(src_dir, staged, error)) {
            fs::remove_all(tmp, ec);
            return 1;
        }
    }

    const fs::path dst = fs::u8path(opt.enabled ? lib_dir(project_dir, opt.name) : disabled_dir(project_dir, opt.name));
    const fs::path other = fs::u8path(opt.enabled ? disabled_dir(project_dir, opt.name) : lib_dir(project_dir, opt.name));
    if (fs::exists(dst, ec)) {
        if (!opt.replace) { fs::remove_all(tmp, ec); error = "библиотека уже существует: " + opt.name; return 1; }
        if (!remove_path(dst, error)) { fs::remove_all(tmp, ec); return 1; }
    }
    if (fs::exists(other, ec)) {
        if (!opt.replace) { fs::remove_all(tmp, ec); error = "библиотека уже существует: " + opt.name; return 1; }
        if (!remove_path(other, error)) { fs::remove_all(tmp, ec); return 1; }
    }
    if (!place_dir(staged, dst, error)) {
        fs::remove_all(tmp, ec);
        return 1;
    }
    fs::remove_all(tmp, ec);

    std::vector<Library> libs;
    if (!load(project_dir, libs, error)) return 1;
    Library lib;
    lib.name = opt.name;
    lib.source = "zip_file";
    lib.location = opt.location;
    lib.version = trim(opt.version);
    lib.sha256 = trim(opt.sha256);
    lib.enabled = opt.enabled;
    lib.managed = true;
    upsert(libs, lib);
    if (!save(project_dir, libs, error)) return 1;
    log("библиотека установлена: " + opt.name);
    return 0;
}

int install_zip_url(const std::string& project_dir, const InstallOptions& opt, const job::Log& log, std::string& error) {
    if (!valid_name(opt.name)) {
        error = "недопустимое имя библиотеки: " + opt.name;
        return 1;
    }
    if (trim(opt.location).empty()) {
        error = "не указан URL";
        return 1;
    }
    std::string tmp_err;
    const fs::path tmp = make_temp_dir("liburl", tmp_err);
    if (tmp.empty()) { error = tmp_err; return 1; }
    const fs::path archive_path = tmp / "download.zip";
    const std::string part = archive_path.u8string() + ".part";
    log("загрузка " + opt.location);
    const int rc = download::download_file(opt.location, part, log);
    if (rc != 0) {
        std::error_code ec; fs::remove_all(tmp, ec);
        error = "не удалось скачать: " + opt.location;
        return rc != 0 ? rc : 1;
    }
    std::error_code ec;
    fs::rename(fs::u8path(part), archive_path, ec);
    if (ec) {
        fs::remove_all(tmp, ec);
        error = "не сохранён архив: " + ec.message();
        return 1;
    }
    if (!verify_sha256(archive_path.u8string(), opt.sha256, log, error)) {
        fs::remove_all(tmp, ec);
        return 1;
    }

    InstallOptions file_opt = opt;
    file_opt.location = archive_path.u8string();
    const int r = install_zip_file(project_dir, file_opt, log, error);
    // Fix metadata source/location to reflect URL.
    if (r == 0) {
        std::vector<Library> libs;
        std::string e2;
        if (load(project_dir, libs, e2)) {
            if (Library* l = find(libs, opt.name)) {
                l->source = "zip_url";
                l->location = opt.location;
                l->version = trim(opt.version);
                l->sha256 = trim(opt.sha256);
                save(project_dir, libs, e2);
            }
        }
    }
    fs::remove_all(tmp, ec);
    return r;
}

int reinstall(const std::string& project_dir, const std::string& name, const job::Log& log, std::string& error) {
    if (!valid_name(name)) {
        error = "недопустимое имя библиотеки: " + name;
        return 1;
    }
    std::vector<Library> libs;
    if (!load(project_dir, libs, error)) return 1;
    const Library* existing = find(libs, name);
    if (!existing) {
        error = "библиотека не найдена в libraries.json: " + name;
        return 1;
    }
    InstallOptions opt;
    opt.name = existing->name;
    opt.location = existing->location;
    opt.version = existing->version;
    opt.sha256 = existing->sha256;
    opt.enabled = existing->enabled;
    opt.replace = true;

    const std::string source = existing->source;
    if (source == "local") {
        return install_local(project_dir, opt, log, error);
    }
    if (source == "zip_file") {
        return install_zip_file(project_dir, opt, log, error);
    }
    if (source == "zip_url") {
        return install_zip_url(project_dir, opt, log, error);
    }
    error = "неизвестный источник библиотеки: " + source;
    return 1;
}

bool remove(const std::string& project_dir, const std::string& name, std::string& error) {
    if (!valid_name(name)) {
        error = "недопустимое имя библиотеки: " + name;
        return false;
    }
    const fs::path on = fs::u8path(lib_dir(project_dir, name));
    const fs::path off = fs::u8path(disabled_dir(project_dir, name));
    std::error_code ec;
    if (fs::exists(on, ec) && !remove_path(on, error)) return false;
    if (fs::exists(off, ec) && !remove_path(off, error)) return false;
    std::vector<Library> libs;
    if (!load(project_dir, libs, error)) return false;
    remove_metadata(libs, name);
    return save(project_dir, libs, error);
}

bool set_enabled(const std::string& project_dir, const std::string& name, bool enabled, std::string& error) {
    if (!valid_name(name)) {
        error = "недопустимое имя библиотеки: " + name;
        return false;
    }
    const fs::path on = fs::u8path(lib_dir(project_dir, name));
    const fs::path off = fs::u8path(disabled_dir(project_dir, name));
    std::error_code ec;
    const bool has_on = fs::exists(on, ec);
    const bool has_off = fs::exists(off, ec);

    if (enabled) {
        if (has_off && !has_on) {
            fs::create_directories(on.parent_path(), ec);
            if (!move_path(off, on, error)) return false;
        } else if (!has_on && !has_off) {
            // No folder; still update metadata if present.
        }
    } else {
        if (has_on && !has_off) {
            fs::create_directories(off.parent_path(), ec);
            if (!move_path(on, off, error)) return false;
        } else if (!has_on && !has_off) {
            // No folder; still update metadata.
        }
    }

    std::vector<Library> libs;
    if (!load(project_dir, libs, error)) return false;
    if (Library* l = find(libs, name)) {
        l->enabled = enabled;
        mark_presence(project_dir, *l);
        // if folder exists on the opposite side, reflect reality
        const bool now_on = is_dir(on);
        const bool now_off = is_dir(off);
        if (now_off && !now_on) l->enabled = false;
        if (now_on) l->enabled = true;
    } else {
        // unmanaged dir: create metadata record so state is persisted
        Library lib;
        lib.name = name;
        lib.source = "local";
        lib.location = (fs::path("lib") / name).u8string();
        lib.enabled = enabled;
        lib.managed = false;
        mark_presence(project_dir, lib);
        // but keep enabled as requested
        const bool now_on = is_dir(on);
        const bool now_off = is_dir(off);
        if (now_off && !now_on) lib.enabled = false;
        else if (now_on) lib.enabled = true;
        else lib.enabled = enabled;
        // store as managed metadata so toggle persists
        lib.managed = true;
        libs.push_back(lib);
    }
    return save(project_dir, libs, error);
}

} // namespace library
