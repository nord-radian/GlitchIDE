#include "esp_build.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <thread>
#include <vector>

#include "cmake_lite.hpp"
#include "esp_errcodes.hpp"
#include "esp_image.hpp"
#include "esp_partition.hpp"
#include "glob.hpp"
#include "idf_components.hpp"
#include "idf_units.hpp"
#include "json.hpp"
#include "compile_db.hpp"
#include "kconfig.hpp"
#include "kconfig_config.hpp"
#include "kconfig_eval.hpp"
#include "kconfig_header.hpp"
#include "ldgen.hpp"
#include "toolchain.hpp"

namespace fs = std::filesystem;

namespace espbuild {

namespace {

// A command-line word for the shell: bare when it has no characters the shell would
// interpret, single-quoted otherwise. Captured flags contain quotes (-DPROJECT_NAME="x"),
// so the words have to survive the shell with their quotes intact.
std::string quote(const std::string& s) {
    bool safe = !s.empty();
    for (char c : s) {
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                           c == '_' || c == '-' || c == '.' || c == '/' || c == ':' || c == '=' || c == ',' ||
                           c == '+';
        if (!plain) {
            safe = false;
            break;
        }
    }
    if (safe) return s;
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') {
            out += "'\\''";
        } else {
            out += c;
        }
    }
    out += "'";
    return out;
}

std::vector<std::string> split(const std::string& text, char sep) {
    std::vector<std::string> out;
    std::string current;
    for (char c : text) {
        if (c == sep) {
            if (!current.empty()) out.push_back(current);
            current.clear();
        } else {
            current += c;
        }
    }
    if (!current.empty()) out.push_back(current);
    return out;
}

// A number expression of a linker script line ("0x800000-0x20"): hex or decimal terms joined by + and -.
bool number_expression(const std::string& text, long long& out) {
    long long total = 0;
    int sign = 1;
    std::size_t i = 0;
    while (i < text.size()) {
        const char c = text[i];
        if (c == ' ' || c == '\t') {
            ++i;
        } else if (c == '+') {
            sign = 1;
            ++i;
        } else if (c == '-') {
            sign = -1;
            ++i;
        } else {
            char* end = nullptr;
            const unsigned long long v = std::strtoull(text.c_str() + i, &end, 0);
            if (end == text.c_str() + i) return false;
            total += sign * static_cast<long long>(v);
            i = static_cast<std::size_t>(end - text.c_str());
            sign = 1;
        }
    }
    out = total;
    return true;
}

// The address range of one MEMORY entry of a linker script: `name (attrs) : org = ..., len = ...`.
// The org of the flash-mapped segments is the segment address plus a 0x20 image header offset.
bool memory_entry_range(const std::string& memory, const std::string& name, std::uint32_t& start,
                        std::uint32_t& end) {
    std::size_t pos = 0;
    while (true) {
        const std::size_t p = memory.find(name, pos);
        if (p == std::string::npos) return false;
        pos = p + name.size();
        const std::size_t eol = memory.find('\n', p);
        const std::string line = memory.substr(p, eol == std::string::npos ? std::string::npos : eol - p);
        const std::size_t org_at = line.find("org =");
        const std::size_t len_at = line.find("len =");
        if (org_at == std::string::npos || len_at == std::string::npos) continue;
        auto value = [&](std::size_t at, long long& out) {
            const std::size_t comma = line.find(',', at);
            return number_expression(line.substr(at + 5, comma == std::string::npos ? std::string::npos : comma - at - 5), out);
        };
        long long org = 0;
        long long len = 0;
        if (!value(org_at, org) || !value(len_at, len) || len <= 0) continue;
        // org is the first mapped address (segment address + 0x20 header offset); the range itself
        // starts at the page base and ends at org + len.
        start = static_cast<std::uint32_t>(org >= 0x20 ? org - 0x20 : org);
        end = static_cast<std::uint32_t>(org + len);
        return true;
    }
}

bool read_file(const fs::path& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::stringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

bool write_file(const fs::path& path, const std::string& text) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    // Rewriting an identical file would touch it and rebuild everything that includes it.
    std::string previous;
    if (read_file(path, previous) && previous == text) return true;
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    out << text;
    return static_cast<bool>(out);
}

bool write_bytes(const fs::path& path, const std::vector<std::uint8_t>& bytes) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    {
        std::ifstream in(path, std::ios::binary);
        if (in) {
            const std::vector<std::uint8_t> previous((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (previous == bytes) return true;
        }
    }
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(out);
}

// Header files an object depends on, from the make-style file of -MMD.
std::vector<fs::path> dependencies(const fs::path& dep_file) {
    std::ifstream in(dep_file);
    std::stringstream ss;
    ss << in.rdbuf();
    std::string text = ss.str();
    for (std::size_t p = text.find("\\\n"); p != std::string::npos; p = text.find("\\\n")) {
        text.replace(p, 2, " ");
    }
    std::vector<fs::path> out;
    std::istringstream in_words(text);
    std::string word;
    bool first = true;
    while (in_words >> word) {
        if (first) {
            first = false;
            if (!word.empty() && word.back() == ':') continue;
        }
        out.push_back(fs::u8path(word));
    }
    return out;
}

bool up_to_date(const fs::path& obj, const fs::path& stamp, const std::string& command, const fs::path& dep_file,
                const fs::path& source) {
    std::error_code ec;
    if (!fs::exists(obj, ec) || !fs::exists(stamp, ec)) return false;
    std::string previous;
    if (!read_file(stamp, previous) || previous != command) return false;
    const auto obj_time = fs::last_write_time(obj, ec);
    if (ec || fs::last_write_time(source, ec) > obj_time) return false;
    if (!fs::exists(dep_file, ec)) return false;
    for (const fs::path& dep : dependencies(dep_file)) {
        if (!fs::exists(dep, ec) || fs::last_write_time(dep, ec) > obj_time) return false;
    }
    return true;
}

struct Process {
    int code = -1;
    std::string output;
};

Process run_capture(const std::string& command) {
#ifdef _WIN32
    FILE* pipe = _popen((command + " 2>&1").c_str(), "r");
#else
    FILE* pipe = popen((command + " 2>&1").c_str(), "r");
#endif
    Process result;
    if (!pipe) return result;
    char buffer[4096];
    while (std::fgets(buffer, sizeof buffer, pipe)) result.output += buffer;
#ifdef _WIN32
    result.code = _pclose(pipe);
#else
    const int status = pclose(pipe);
    result.code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
    return result;
}

struct Unit {
    std::string src;
    std::string obj;
    int includes = -1;
    int defines = -1;
    int flags = -1;
    bool cxx = false;
};

struct Archive {
    std::string name;
    std::vector<int> members;
};

struct Errcode {
    std::string component;
    std::vector<std::string> headers;
    std::vector<std::string> context;
};

struct Description {
    std::string idf_version;
    std::string prefix;
    std::string compiler;
    std::vector<std::vector<std::string>> include_sets;
    std::vector<std::vector<std::string>> define_sets;
    std::vector<std::vector<std::string>> flag_sets;
    std::vector<Unit> units;
    std::vector<Archive> archives;
    std::vector<Errcode> errcodes;
    std::vector<std::string> fragments;
    std::vector<std::string> ldgen_order;
    std::vector<std::string> link_flags;
    std::vector<std::string> link_paths;
    std::vector<std::string> link_libs;
    std::vector<int> link_objects;
    std::string link_compiler;
    std::vector<std::string> kconfigs;
    std::vector<std::string> projbuild;
    std::vector<std::string> renames;
    std::map<std::string, std::string> env;
    bool minimal = false;
    std::string ld_kind;
    std::string ld_memory;
    std::string ld_sections;
    std::vector<std::string> ld_includes;
    std::optional<Unit> main;
};

const json::Value* field(const json::Value& v, const char* name) {
    return v.find(name);
}

std::vector<std::string> strings(const json::Value& v, const char* name) {
    return v.list(name);
}

std::vector<std::vector<std::string>> string_sets(const json::Value& v, const char* name) {
    std::vector<std::vector<std::string>> out;
    const json::Value* list = field(v, name);
    if (!list || list->type != json::Value::Type::Array) return out;
    for (const json::Value& set : list->items) {
        std::vector<std::string> tokens;
        for (const json::Value& token : set.items) tokens.push_back(token.string);
        out.push_back(std::move(tokens));
    }
    return out;
}

int number(const json::Value& v, const char* name, int fallback = 0) {
    const json::Value* n = field(v, name);
    return n && n->type == json::Value::Type::Number ? static_cast<int>(n->number) : fallback;
}

bool load_description(const fs::path& path, Description& out, std::string& error) {
    std::string text;
    if (!read_file(path, text)) {
        error = "не прочитан " + path.u8string();
        return false;
    }
    json::Value root;
    if (!json::parse(text, root, error)) return false;
    out.idf_version = root.text("idf_version");
    out.prefix = root.text("prefix");
    out.compiler = root.text("compiler", "gcc");
    out.include_sets = string_sets(root, "include_sets");
    out.define_sets = string_sets(root, "define_sets");
    out.flag_sets = string_sets(root, "flag_sets");
    if (const json::Value* units = field(root, "units")) {
        for (const json::Value& u : units->items) {
            Unit unit;
            unit.src = u.text("src");
            unit.obj = u.text("obj");
            unit.includes = number(u, "inc", -1);
            unit.defines = number(u, "def", -1);
            unit.flags = number(u, "flags", -1);
            const json::Value* cxx = field(u, "cxx");
            unit.cxx = cxx && (cxx->boolean || cxx->type == json::Value::Type::String);
            out.units.push_back(std::move(unit));
        }
    }
    if (const json::Value* archives = field(root, "archives")) {
        for (const json::Value& a : archives->items) {
            Archive archive;
            archive.name = a.text("name");
            if (const json::Value* members = field(a, "members")) {
                for (const json::Value& m : members->items) archive.members.push_back(static_cast<int>(m.number));
            }
            out.archives.push_back(std::move(archive));
        }
    }
    if (const json::Value* codes = field(root, "errcodes")) {
        for (const json::Value& e : codes->items) {
            Errcode code;
            code.component = e.text("component");
            code.headers = strings(e, "headers");
            code.context = strings(e, "context");
            out.errcodes.push_back(std::move(code));
        }
    }
    out.fragments = strings(root, "fragments");
    out.ldgen_order = strings(root, "ldgen_library_order");
    if (const json::Value* link = field(root, "link")) {
        out.link_flags = strings(*link, "flags");
        out.link_paths = strings(*link, "paths");
        out.link_libs = strings(*link, "libs");
        out.link_compiler = link->text("compiler", "gcc");
        if (const json::Value* objects = field(*link, "objects")) {
            for (const json::Value& o : objects->items) out.link_objects.push_back(static_cast<int>(o.number));
        }
    }
    if (const json::Value* config = field(root, "config")) {
        out.kconfigs = strings(*config, "kconfigs");
        out.projbuild = strings(*config, "projbuild");
        out.renames = strings(*config, "renames");
        const json::Value* minimal = field(*config, "minimal");
        out.minimal = minimal && minimal->boolean;
        if (const json::Value* env = field(*config, "env")) {
            for (std::size_t i = 0; i < env->items.size(); ++i) {
                const json::Value& value = env->items[i];
                out.env[env->keys[i]] = value.type == json::Value::Type::String ? value.string : std::string();
            }
        }
    }
    if (const json::Value* ld = field(root, "ld")) {
        out.ld_kind = ld->text("kind");
        out.ld_memory = ld->text("memory_template");
        out.ld_sections = ld->text("sections_template");
        out.ld_includes = strings(*ld, "include_dirs");
    }
    if (const json::Value* main = field(root, "main")) {
        Unit unit;
        const auto inc = string_sets(*main, "include_sets");
        const auto def = string_sets(*main, "define_sets");
        const auto flg = string_sets(*main, "flag_sets");
        if (!inc.empty()) {
            unit.includes = static_cast<int>(out.include_sets.size());
            out.include_sets.push_back(inc[0]);
        }
        if (!def.empty()) {
            unit.defines = static_cast<int>(out.define_sets.size());
            out.define_sets.push_back(def[0]);
        }
        if (!flg.empty()) {
            unit.flags = static_cast<int>(out.flag_sets.size());
            out.flag_sets.push_back(flg[0]);
        }
        out.main = std::move(unit);
    }
    return true;
}

struct ConfigResult {
    kconfig::Database db;
    kconfig::Values values;

    std::string value(const std::string& name) const {
        for (std::size_t i = 0; i < values.names.size(); ++i) {
            if (values.names[i] == name) return values.values[i];
        }
        return {};
    }
};

class Builder {
public:
    Builder(const Options& options, const job::Log& log) : options_(options), log_(log) {}

    int build(Result& out);

private:
    struct Layout {
        fs::path root;
        fs::path config;
        fs::path objects;
        fs::path libraries;
        fs::path ld;
        fs::path errcodes;
    };

    void expand(std::string& text) const;
    std::string compiler(const std::string& kind) const;
    std::string tool(const std::string& name) const;
    bool prepare(const fs::path& root, bool bootloader, Layout& layout);
    bool configure(const Description& d, const Layout& layout, ConfigResult& out);
    bool errcodes(const Description& d, const Layout& layout);
    bool project_units(const Description& d, std::vector<Unit>& units) const;
    bool compile(const Description& d, const Layout& layout, const std::vector<Unit>& units,
                 const std::vector<fs::path>& extra_includes, const std::vector<std::string>& extra_flags,
                 std::vector<fs::path>& objects);
    std::vector<std::string> project_flags() const;
    bool archive(const Description& d, const Layout& layout, const std::vector<Unit>& units,
                 const std::vector<fs::path>& project_objects);
    bool linker_scripts(const Description& d, const Layout& layout, const ConfigResult& config);
    bool link(const Description& d, const Layout& layout, const std::vector<Unit>& units, const std::string& name);
    bool image(const ConfigResult& config, bool application, const fs::path& elf, const fs::path& bin);

    const Options& options_;
    const job::Log& log_;
    mutable std::mutex log_mutex_;
    const Layout* layout_ = nullptr;
    // compile_commands.json entries per build root: the app and the bootloader have their own.
    std::map<std::string, std::vector<compile_db::Unit>> compile_db_;
    // Flash-mapped (MMU) address ranges of the chip, from the target's memory linker script; the
    // image builder has to tell these segments apart from RAM ones. Defaults are ESP32's.
    std::uint32_t irom_start_ = 0x400D0000;
    std::uint32_t irom_end_ = 0x40400000;
    std::uint32_t drom_start_ = 0x3F400000;
    std::uint32_t drom_end_ = 0x3F800000;

    void say(const std::string& line) {
        std::lock_guard<std::mutex> lock(log_mutex_);
        log_(line);
    }
};

void Builder::expand(std::string& text) const {
    const std::string app_name = options_.app_name.empty() ? std::string("firmware") : options_.app_name;
    std::vector<std::pair<std::string, std::string>> tokens = {
        {"@TOOLCHAIN@", options_.toolchain_dir},
        {"@PROJECT@", options_.project_dir},
        {"@IDF@", options_.idf_root},
        {"@APP_NAME@", app_name},
    };
    if (layout_) {
        tokens.push_back({"@CONFIG@", layout_->config.u8string()});
        tokens.push_back({"@BUILD@", layout_->root.u8string()});
    }
    for (const auto& [token, value] : tokens) {
        for (std::size_t p = text.find(token); p != std::string::npos; p = text.find(token, p + value.size())) {
            text.replace(p, token.size(), value);
        }
    }
}

std::string Builder::tool(const std::string& name) const {
    const std::string prefix = options_.compiler_prefix.empty() ? "xtensa-esp32-elf-" : options_.compiler_prefix;
    return toolchain::tool_command(options_.toolchain_dir, prefix, name);
}

std::string Builder::compiler(const std::string& kind) const {
    return tool(kind == "g++" ? "g++" : "gcc");
}

bool Builder::prepare(const fs::path& root, bool bootloader, Layout& layout) {
    layout.root = root;
    layout.config = root / "config";
    layout.objects = root / "obj";
    layout.libraries = root / "lib";
    layout.ld = bootloader ? root / "ld" : root / "esp-idf" / "esp_system" / "ld";
    layout.errcodes = root / "esp_err_codes";
    std::error_code ec;
    for (const fs::path& dir : {layout.root, layout.config, layout.objects, layout.libraries, layout.ld, layout.errcodes}) {
        fs::create_directories(dir, ec);
        if (ec) return false;
    }
    return true;
}

bool Builder::configure(const Description& d, const Layout& layout, ConfigResult& out) {
    std::vector<std::pair<std::string, std::string>> env;
    for (const auto& [key, value] : d.env) {
        std::string text = value;
        expand(text);
        env.push_back({key, text});
    }
    auto set_env = [&](const std::string& name, const std::string& value) {
        for (auto& kv : env) {
            if (kv.first == name) {
                kv.second = value;
                return;
            }
        }
        env.push_back({name, value});
    };

    auto source_list = [&](const std::vector<std::string>& paths) {
        std::vector<std::string> expanded = paths;
        for (std::string& p : expanded) expand(p);
        std::string text;
        for (std::size_t i = 0; i < expanded.size(); ++i) {
            if (i) text += '\n';
            text += "source \"" + expanded[i] + "\"";
        }
        return text;
    };
    const fs::path kconfigs_file = layout.root / "kconfigs.in";
    const fs::path projbuild_file = layout.root / "kconfigs_projbuild.in";
    if (!write_file(kconfigs_file, source_list(d.kconfigs))) return false;
    if (!write_file(projbuild_file, source_list(d.projbuild))) return false;
    set_env("COMPONENT_KCONFIGS_SOURCE_FILE", kconfigs_file.u8string());
    set_env("COMPONENT_KCONFIGS_PROJBUILD_SOURCE_FILE", projbuild_file.u8string());
    set_env("IDF_MINIMAL_BUILD", d.minimal ? "y" : "n");
    set_env("IDF_INIT_VERSION", d.idf_version);

    kconfig::Renames renames;
    std::string error;
    std::vector<std::string> rename_paths = d.renames;
    for (std::string& p : rename_paths) expand(p);
    if (!kconfig::load_renames(rename_paths, renames, error)) {
        say(error);
        return false;
    }

    std::map<std::string, std::string> user;
    const fs::path project = fs::path(options_.project_dir);
    std::vector<fs::path> configs = {project / "sdkconfig.defaults"};
    configs.push_back(options_.sdkconfig.empty() ? project / "sdkconfig" : fs::path(options_.sdkconfig));
    for (const fs::path& config : configs) {
        std::error_code ec;
        if (!fs::exists(config, ec)) continue;
        if (!kconfig::load_config(config.u8string(), &renames, user, error)) {
            say(error);
            return false;
        }
    }

    const std::string root = (fs::path(options_.idf_root) / "Kconfig").u8string();
    if (!kconfig::parse(root, options_.idf_root, env, out.db, error)) {
        say(error);
        return false;
    }
    if (!kconfig::evaluate(out.db, env, out.values, error, user)) {
        say(error);
        return false;
    }

    const std::string heading = "/*\n * Automatically generated file. DO NOT EDIT.\n * Espressif IoT Development Framework (ESP-IDF) " +
                                d.idf_version + " Configuration Header\n */\n#pragma once\n";
    const std::string cmake_heading =
        "#\n# Automatically generated file. DO NOT EDIT.\n# Espressif IoT Development Framework (ESP-IDF) Configuration cmake include file\n#\n";
    if (!write_file(layout.config / "sdkconfig.h", kconfig::autoconf_header(out.db, out.values, heading, &renames))) return false;
    if (!write_file(layout.config / "sdkconfig.cmake", kconfig::cmake_include(out.db, out.values, cmake_heading, &renames))) return false;
    if (!write_file(layout.config / "sdkconfig.json", kconfig::json_values(out.db, out.values))) return false;
    return true;
}

bool Builder::errcodes(const Description& d, const Layout& layout) {
    for (const Errcode& code : d.errcodes) {
        std::vector<std::string> headers = code.headers;
        std::vector<std::string> context = code.context;
        for (std::string& p : headers) expand(p);
        for (std::string& p : context) expand(p);
        std::string csv, source, error;
        if (!esp::errcodes::extract_csv(headers, context, options_.idf_root, true, csv, error)) {
            say(error);
            return false;
        }
        const fs::path csv_path = layout.errcodes / (code.component + "_err_codes.csv");
        const fs::path source_path = layout.errcodes / (code.component + "_esp_err_codes.c");
        if (!write_file(csv_path, csv)) return false;
        std::vector<std::string> names;
        for (const std::string& h : headers) names.push_back(fs::path(h).filename().u8string());
        const std::time_t now = std::time(nullptr);
        const int year = std::localtime(&now)->tm_year + 1900;
        if (!esp::errcodes::generate_c(csv, code.component, names, year, source, error)) {
            say(error);
            return false;
        }
        if (!write_file(source_path, source)) return false;
    }
    return true;
}

bool Builder::project_units(const Description& d, std::vector<Unit>& units) const {
    if (!d.main) return true;
    const fs::path src_dir = options_.main_dir.empty() ? fs::path(options_.project_dir) / "src" : fs::path(options_.main_dir);
    std::error_code ec;
    if (!fs::exists(src_dir, ec)) return true;
    for (const char* pattern : {"**/*.c", "**/*.cpp", "**/*.cc", "**/*.S", "**/*.s", "**/*.cxx"}) {
        for (const std::string& rel : glob::expand(src_dir.u8string(), pattern)) {
            Unit unit;
            unit.src = (src_dir / fs::u8path(rel)).u8string();
            unit.obj = "obj/main/" + rel + ".o";
            unit.includes = d.main->includes;
            unit.defines = d.main->defines;
            unit.flags = d.main->flags;
            unit.cxx = rel.size() >= 4 && (rel.compare(rel.size() - 4, 4, ".cpp") == 0 ||
                                           rel.compare(rel.size() - 4, 4, ".cxx") == 0 ||
                                           rel.compare(rel.size() - 4, 4, ".cc") == 0);
            units.push_back(std::move(unit));
        }
    }
    return true;
}

std::vector<std::string> Builder::project_flags() const {
    std::vector<std::string> out;
    auto add_words = [&out](const std::string& text) {
        for (const std::string& w : split(text, ' ')) {
            if (!w.empty()) out.push_back(w);
        }
    };
    add_words(options_.opt);
    if (!options_.c_std.empty()) out.push_back("-std=" + options_.c_std);
    if (options_.debug) out.push_back("-g");
    if (options_.extra_warnings) out.push_back("-Wextra");
    add_words(options_.cflags);
    return out;
}

bool Builder::compile(const Description& d, const Layout& layout, const std::vector<Unit>& units,
                      const std::vector<fs::path>& extra_includes, const std::vector<std::string>& extra_flags,
                      std::vector<fs::path>& objects) {
    struct Task {
        std::string label;
        std::string command;
        fs::path obj;
        fs::path dep;
        fs::path stamp;
        fs::path src;
    };
    std::vector<Task> tasks;
    for (const Unit& unit : units) {
        std::vector<std::string> flags;
        for (const fs::path& inc : extra_includes) flags.push_back("-I" + quote(inc.u8string()));
        if (unit.includes >= 0 && unit.includes < static_cast<int>(d.include_sets.size())) {
            for (const std::string& f : d.include_sets[unit.includes]) flags.push_back(f);
        }
        if (unit.defines >= 0 && unit.defines < static_cast<int>(d.define_sets.size())) {
            for (const std::string& f : d.define_sets[unit.defines]) flags.push_back(f);
        }
        if (unit.flags >= 0 && unit.flags < static_cast<int>(d.flag_sets.size())) {
            for (const std::string& f : d.flag_sets[unit.flags]) flags.push_back(f);
        }
        flags.insert(flags.end(), extra_flags.begin(), extra_flags.end());
        for (std::string& f : flags) expand(f);
        flags.erase(std::remove(flags.begin(), flags.end(), "-fdiagnostics-color=always"), flags.end());

        std::string src = unit.src;
        expand(src);
        const fs::path obj = layout.root / fs::u8path(unit.obj);
        const fs::path dep = fs::path(obj.u8string() + ".d");
        const fs::path stamp = fs::path(obj.u8string() + ".cmd");
        std::error_code ec;
        fs::create_directories(obj.parent_path(), ec);

        std::string command = compiler(unit.cxx ? "g++" : "gcc") + " -c " + quote(src) + " -o " +
                              quote(obj.u8string()) + " -MMD -MP -MF " + quote(dep.u8string()) + " -MT " +
                              quote(obj.u8string());
        for (const std::string& f : flags) command += " " + quote(f);
        compile_db_[layout.root.u8string()].push_back(
            {command, fs::absolute(fs::u8path(options_.project_dir)).u8string(), fs::absolute(fs::u8path(src)).u8string()});
        if (!up_to_date(obj, stamp, command, dep, fs::u8path(src))) {
            tasks.push_back({src, command, obj, dep, stamp, fs::u8path(src)});
        }
        objects.push_back(obj);
    }

    {
        const std::vector<compile_db::Unit>& entries = compile_db_[layout.root.u8string()];
        std::string db_error;
        if (!compile_db::write_file((layout.root / "compile_commands.json").u8string(), entries, db_error)) {
            say(db_error);
        }
    }

    std::atomic<std::size_t> next{0};
    std::atomic<bool> failed{false};
    const unsigned cpus = std::max(1u, std::thread::hardware_concurrency());
    const int workers = options_.jobs > 0 ? options_.jobs : static_cast<int>(cpus);
    std::vector<std::thread> threads;
    for (int i = 0; i < workers; ++i) {
        threads.emplace_back([&] {
            while (true) {
                const std::size_t index = next.fetch_add(1);
                if (index >= tasks.size() || failed.load()) return;
                const Task& task = tasks[index];
                say("CC " + task.label);
                const Process p = run_capture(task.command);
                if (p.code != 0) {
                    say("ошибка компиляции: " + task.label);
                    for (const std::string& line : split(p.output, '\n')) {
                        if (!line.empty()) say(line);
                    }
                    failed = true;
                    return;
                }
                write_file(task.stamp, task.command);
            }
        });
    }
    for (std::thread& t : threads) t.join();
    return !failed.load();
}

bool Builder::archive(const Description& d, const Layout& layout, const std::vector<Unit>& units,
                      const std::vector<fs::path>& project_objects) {
    for (const Archive& a : d.archives) {
        const fs::path out = layout.libraries / a.name;
        std::vector<fs::path> members;
        for (int index : a.members) {
            if (index < 0 || index >= static_cast<int>(units.size())) continue;
            members.push_back(layout.root / fs::u8path(units[index].obj));
        }
        if (a.name == "libmain.a" && d.main) members = project_objects;
        std::error_code ec;
        fs::remove(out, ec);
        std::string command = tool("gcc-ar") + " qc " + quote(out.u8string());
        for (const fs::path& m : members) command += " " + quote(m.u8string());
        const Process p = run_capture(command);
        if (p.code != 0) {
            say("не собрана библиотека " + a.name);
            for (const std::string& line : split(p.output, '\n')) {
                if (!line.empty()) say(line);
            }
            return false;
        }
        const Process r = run_capture(tool("gcc-ranlib") + " " + quote(out.u8string()));
        if (r.code != 0) {
            say("не проиндексирована библиотека " + a.name);
            return false;
        }
    }
    return true;
}

bool Builder::linker_scripts(const Description& d, const Layout& layout, const ConfigResult& config) {
    std::vector<std::string> includes;
    for (std::string inc : d.ld_includes) {
        expand(inc);
        includes.push_back("-I");
        includes.push_back(inc);
    }

    auto preprocess = [&](const std::string& input, std::string& text) {
        std::string src = input;
        expand(src);
        std::string command = compiler("gcc") + " -P -x c -E -C";
        for (const std::string& inc : includes) command += " " + quote(inc);
        command += " " + quote(src);
        const Process p = run_capture(command);
        if (p.code != 0) {
            say("не обработан " + src);
            for (const std::string& line : split(p.output, '\n')) {
                if (!line.empty()) say(line);
            }
            return false;
        }
        text = p.output;
        // The templates keep "\n" as a literal two-character sequence where a line break is
        // wanted (CMake replaced it before running the preprocessor); undo that here.
        for (std::size_t q = text.find("\\n"); q != std::string::npos; q = text.find("\\n", q + 1)) {
            text.replace(q, 2, "\n");
        }
        return true;
    };

    std::string memory;
    if (!preprocess(d.ld_memory, memory)) return false;
    {
        // The flash-mapped segments of the chip: the bootloader script has no such entries, so the
        // application's ranges stay in effect for it.
        std::uint32_t start = 0, end = 0;
        if (memory_entry_range(memory, "iram0_2_seg", start, end) ||
            memory_entry_range(memory, "irom_seg", start, end)) {
            irom_start_ = start;
            irom_end_ = end;
        }
        if (memory_entry_range(memory, "drom0_0_seg", start, end) ||
            memory_entry_range(memory, "drom_seg", start, end)) {
            drom_start_ = start;
            drom_end_ = end;
        }
    }
    const fs::path memory_path = layout.ld / (d.ld_kind == "bootloader" ? "bootloader.memory.ld" : "memory.ld");
    if (!write_file(memory_path, memory)) return false;
    if (d.ld_kind == "bootloader") {
        std::string sections;
        if (!preprocess(d.ld_sections, sections)) return false;
        return write_file(layout.ld / "bootloader.sections.ld", sections);
    }

    const fs::path template_path = layout.ld / "sections.ld.in";
    std::string sections;
    if (!preprocess(d.ld_sections, sections)) return false;
    if (!write_file(template_path, sections)) return false;

    auto cond = [&](const std::string& expression, bool& value, std::string& error) {
        const int t = kconfig::evaluate_expression(config.db, config.values, expression);
        if (t == 1) {
            error = "условие дало m: " + expression;
            return false;
        }
        value = t == 2;
        return true;
    };

    ldgen::Generation generation;
    std::string error;
    for (const std::string& raw : d.fragments) {
        std::string path = raw;
        expand(path);
        std::vector<ldgen::Fragment> fragments;
        if (!ldgen::parse_fragment_file(path, cond, fragments, error)) {
            say(error);
            return false;
        }
        if (!generation.add_fragments(fragments, error)) {
            say(error);
            return false;
        }
    }
    std::vector<ldgen::Library> libraries;
    for (const std::string& entry : d.ldgen_order) {
        // Built archives are named after the captured build paths; the IDF tree also ships
        // prebuilt archives (libxt_hal.a), which are read where they are.
        fs::path path;
        if (entry.rfind("@BUILD@/", 0) == 0 || entry.find('/') == std::string::npos) {
            path = layout.libraries / fs::u8path(entry).filename();
        } else {
            std::string text = entry;
            expand(text);
            path = fs::u8path(text);
        }
        ldgen::Library library;
        if (!ldgen::read_library(path.u8string(), library, error)) {
            say(error);
            return false;
        }
        libraries.push_back(std::move(library));
    }
    bool non_contiguous = false;
    if (!cond("SOC_MEM_NON_CONTIGUOUS_SRAM", non_contiguous, error)) {
        say(error);
        return false;
    }
    ldgen::Commands commands;
    if (!generation.generate(libraries, non_contiguous, commands, error)) {
        say(error);
        return false;
    }
    std::string text;
    if (!ldgen::fill_template(template_path.u8string(), commands, text, error)) {
        say(error);
        return false;
    }
    return write_file(layout.ld / "sections.ld", text);
}

bool Builder::link(const Description& d, const Layout& layout, const std::vector<Unit>& units, const std::string& name) {
    std::vector<std::string> args;
    for (std::string f : d.link_flags) {
        expand(f);
        if (f.rfind("-Wl,--Map=", 0) == 0) continue;
        args.push_back(f);
    }
    const fs::path elf = layout.root / (name + ".elf");
    const fs::path map = layout.root / (name + ".map");
    args.push_back("-Wl,--Map=" + quote(map.u8string()));
    for (int index : d.link_objects) {
        if (index >= 0 && index < static_cast<int>(units.size())) {
            args.push_back(quote((layout.root / fs::u8path(units[index].obj)).u8string()));
        }
    }
    if (name != "bootloader") {
        for (const std::string& f : split(options_.ldflags, ' ')) {
            if (!f.empty()) args.push_back(f);
        }
    }
    args.push_back("-o");
    args.push_back(quote(elf.u8string()));
    for (std::string p : d.link_paths) {
        expand(p);
        args.push_back(p);
    }
    for (std::string lib : d.link_libs) {
        expand(lib);
        args.push_back(lib);
    }
    std::string command = compiler(d.link_compiler);
    for (const std::string& a : args) command += " " + quote(a);
    say("LD " + elf.filename().u8string());
    const Process p = run_capture(command);
    if (p.code != 0) {
        say("ошибка компоновки: " + command);
        for (const std::string& line : split(p.output, '\n')) {
            if (!line.empty()) say(line);
        }
        return false;
    }
    return true;
}

bool Builder::image(const ConfigResult& config, bool application, const fs::path& elf, const fs::path& bin) {
    esp::ImageOptions options;
    // Flash-mapped (MMU) ranges differ per chip; defaults match ESP32.
    if (options_.idf_target == "esp32c3") {
        options.irom_start = 0x42000000;
        options.irom_end = 0x42800000;
        options.drom_start = 0x3C000000;
        options.drom_end = 0x3C800000;
    } else if (options_.idf_target == "esp32s2") {
        options.irom_start = 0x40080000;
        options.irom_end = 0x40800000;
        options.drom_start = 0x3F000000;
        options.drom_end = 0x3F400000;
    } else if (options_.idf_target == "esp32s3") {
        options.irom_start = 0x42000000;
        options.irom_end = 0x44000000;
        options.drom_start = 0x3C000000;
        options.drom_end = 0x3E000000;
    }
    // The target's own memory linker script, when it declares the flash-mapped segments, is the
    // exact source of these ranges (the table above covers targets whose script has none).
    options.irom_start = irom_start_;
    options.irom_end = irom_end_;
    options.drom_start = drom_start_;
    options.drom_end = drom_end_;
    const std::string mode = config.value("ESPTOOLPY_FLASHMODE");
    options.flash_mode = mode == "qio" ? 0 : mode == "qout" ? 1 : mode == "dio" ? 2 : 3;
    const std::string freq = config.value("ESPTOOLPY_FLASHFREQ");
    const int freq_code = freq == "80m" ? 0xF : freq == "40m" ? 0x0 : freq == "26m" ? 0x1 : 0x2;
    const std::string size = config.value("ESPTOOLPY_FLASHSIZE");
    const int size_code = size == "1MB" ? 0 : size == "2MB" ? 1 : size == "4MB" ? 2 : size == "8MB" ? 3
                          : size == "16MB" ? 4 : 1;
    options.flash_size_freq = static_cast<std::uint8_t>((size_code << 4) | freq_code);
    const std::string min_rev = config.value("ESP_REV_MIN_FULL");
    const std::string max_rev = config.value("ESP_REV_MAX_FULL");
    options.min_rev_full = static_cast<std::uint16_t>(std::strtoul(min_rev.empty() ? "0" : min_rev.c_str(), nullptr, 10));
    options.max_rev_full = static_cast<std::uint16_t>(std::strtoul(max_rev.empty() ? "399" : max_rev.c_str(), nullptr, 10));

    std::string error;
    if (application) {
        options.elf_sha256_offset = 0xB0;
        if (!esp::file_sha256(elf.u8string(), options.elf_sha256, error)) {
            say(error);
            return false;
        }
    }
    std::vector<esp::Segment> segments;
    std::uint32_t entry = 0;
    if (!esp::read_elf_segments(elf.u8string(), segments, entry, error)) {
        say(error);
        return false;
    }
    std::vector<std::uint8_t> bytes;
    if (!esp::make_esp32_image(std::move(segments), entry, options, bytes, error)) {
        say(error);
        return false;
    }
    return write_bytes(bin, bytes);
}


static std::vector<std::string> parse_cmake_component_list(const fs::path& cmakelists) {
    std::string text;
    if (!read_file(cmakelists, text)) return {};
    std::vector<std::string> out;
    std::size_t pos = 0;
    while (pos < text.size()) {
        std::size_t s = text.find("set(", pos);
        if (s == std::string::npos) s = text.find("set (", pos);
        if (s == std::string::npos) break;
        std::size_t open = text.find('(', s);
        if (open == std::string::npos) break;
        std::size_t i = open + 1;
        while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '\n' || text[i] == '\r')) ++i;
        std::size_t n0 = i;
        while (i < text.size() && (std::isalnum((unsigned char)text[i]) || text[i] == '_')) ++i;
        std::string name = text.substr(n0, i - n0);
        int depth = 0; std::size_t close = open;
        for (; close < text.size(); ++close) {
            if (text[close] == '(') ++depth;
            else if (text[close] == ')') { --depth; if (depth == 0) break; }
        }
        if (close >= text.size()) break;
        if (name == "COMPONENTS") {
            std::string body = text.substr(i, close - i);
            std::string tok;
            for (size_t k = 0; k <= body.size(); ++k) {
                char c = k < body.size() ? body[k] : ' ';
                if (std::isspace((unsigned char)c) || c == '"' || c == '\'') {
                    if (!tok.empty()) { out.push_back(tok); tok.clear(); }
                } else if (c == '#') {
                    if (!tok.empty()) { out.push_back(tok); tok.clear(); }
                    while (k < body.size() && body[k] != '\n') ++k;
                } else {
                    tok += c;
                }
            }
            std::vector<std::string> uniq;
            for (auto& v : out) if (std::find(uniq.begin(), uniq.end(), v) == uniq.end()) uniq.push_back(v);
            return uniq;
        }
        pos = close + 1;
    }
    return {};
}

static std::string idf_token(const std::string& idf_root, const std::string& path) {
    const std::string root = fs::u8path(idf_root).lexically_normal().u8string();
    const std::string p = fs::u8path(path).lexically_normal().u8string();
    if (p == root) return "@IDF@";
    if (p.rfind(root + "/", 0) == 0) return "@IDF@/" + p.substr(root.size() + 1);
    return p;
}

static std::string comp_path(const cmake::Component& c, const std::string& rel) {
    if (rel.empty()) return {};
    fs::path p = fs::u8path(rel);
    if (p.is_absolute()) return p.lexically_normal().u8string();
    return (fs::u8path(c.dir) / p).lexically_normal().u8string();
}


static std::string upper_ascii(std::string s) {
    for (char& c : s) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return s;
}

static Description generate_app_description(const idf::Project& project,
                                            const std::vector<cmake::Component>& build,
                                            const std::string& main_component_name,
                                            const Options& options,
                                            bool bootloader = false) {
    const std::string idf_target = options.idf_target.empty() ? project.target : options.idf_target;
    const std::string ld_dir = options.ld_dir.empty() ? idf_target : options.ld_dir;
    const std::string prefix = options.compiler_prefix.empty() ? "xtensa-esp32-elf-" : options.compiler_prefix;
    Description d;
    d.idf_version = project.idf_version;
    d.prefix = prefix;
    d.compiler = "gcc";
    d.link_compiler = bootloader ? "gcc" : "g++";
    d.minimal = true;
    d.ld_kind = bootloader ? "bootloader" : "app";
    if (bootloader) {
        d.ld_memory = "@IDF@/components/bootloader/subproject/main/ld/" + ld_dir + "/bootloader.memory.ld.in";
        d.ld_sections = "@IDF@/components/bootloader/subproject/main/ld/" + ld_dir + "/bootloader.sections.ld.in";
        d.ld_includes = {"@CONFIG@", "@IDF@/components/bootloader/subproject/main/ld", "@IDF@/components/esp_system/ld"};
    } else {
        d.ld_memory = "@IDF@/components/esp_system/ld/" + ld_dir + "/memory.ld.in";
        d.ld_sections = "@IDF@/components/esp_system/ld/" + ld_dir + "/sections.ld.in";
        d.ld_includes = {"@CONFIG@", "@IDF@/components/esp_system/ld"};
    }

    // Config lists.
    auto push_unique = [](std::vector<std::string>& v, const std::string& s) {
        if (s.empty()) return;
        if (std::find(v.begin(), v.end(), s) == v.end()) v.push_back(s);
    };
    for (const auto& c : build) {
        std::string k = c.kconfig.empty() ? (fs::u8path(c.dir) / "Kconfig").u8string() : comp_path(c, c.kconfig);
        std::string kp = c.kconfig_projbuild.empty() ? (fs::u8path(c.dir) / "Kconfig.projbuild").u8string() : comp_path(c, c.kconfig_projbuild);
        std::string sr = c.sdkconfig_rename.empty() ? (fs::u8path(c.dir) / "sdkconfig.rename").u8string() : comp_path(c, c.sdkconfig_rename);
        std::error_code ec;
        if (!c.kconfig.empty() || fs::exists(k, ec)) push_unique(d.kconfigs, idf_token(project.idf_root, k));
        ec.clear(); if (!c.kconfig_projbuild.empty() || fs::exists(kp, ec)) push_unique(d.projbuild, idf_token(project.idf_root, kp));
        ec.clear(); if (!c.sdkconfig_rename.empty() || fs::exists(sr, ec)) push_unique(d.renames, idf_token(project.idf_root, sr));
    }
    // Root sdkconfig.rename (IDF has it)
    {
        fs::path root = fs::u8path(project.idf_root) / "sdkconfig.rename";
        std::error_code ec; if (fs::exists(root, ec)) push_unique(d.renames, idf_token(project.idf_root, root.u8string()));
    }
    d.env["IDF_TARGET"] = project.target;
    d.env["IDF_TOOLCHAIN"] = "gcc";
    d.env["IDF_VERSION"] = project.idf_version;
    d.env["IDF_ENV_FPGA"] = "";
    d.env["IDF_PATH"] = "@IDF@";
    d.env["KCONFIG_PROMPTLESS_NO_WARN"] = "1";
    d.env["COMPONENT_KCONFIGS_SOURCE_FILE"] = "@BUILD@/config/kconfigs.in";
    d.env["COMPONENT_KCONFIGS_PROJBUILD_SOURCE_FILE"] = "@BUILD@/config/kconfigs_projbuild.in";
    auto join = [](const std::vector<std::string>& v){ std::string o; for(size_t i=0;i<v.size();++i){ if(i)o+=";"; o+=v[i]; } return o; };
    d.env["COMPONENT_KCONFIGS"] = join(d.kconfigs);
    d.env["COMPONENT_KCONFIGS_PROJBUILD"] = join(d.projbuild);
    d.env["COMPONENT_SDKCONFIG_RENAMES"] = join(d.renames);

    // Units / archives (exclude project main component sources - they are compiled as project units).
    const std::vector<std::string> arch_flags = options.idf_arch_flags.empty()
        ? std::vector<std::string>{"-Wno-frame-address","-mlongcalls"}
        : options.idf_arch_flags;
    auto with_arch = [&](std::initializer_list<const char*> common) {
        std::vector<std::string> v = arch_flags;
        v.insert(v.end(), common.begin(), common.end());
        return v;
    };
    idf::BaseFlags base;
    base.c = with_arch({"-fno-builtin-memcpy","-fno-builtin-memset","-fno-builtin-bzero","-specs=picolibc.specs","-fdiagnostics-color=always","-ffunction-sections","-fdata-sections","-Wall","-Werror","-Wno-error=unused-function","-Wno-error=unused-variable","-Wno-error=unused-but-set-variable","-Wno-error=deprecated-declarations","-Wextra","-Wno-error=extra","-Wno-unused-parameter","-Wno-sign-compare","-Wno-enum-conversion","-gdwarf-4","-ggdb","-Og","-fno-shrink-wrap","-Wunused-but-set-variable=1","-fmacro-prefix-map=@PROJECT@=.","-fmacro-prefix-map=@IDF@=/IDF","-fstrict-volatile-bitfields","-fno-lto","-fno-jump-tables","-fno-tree-switch-conversion","-std=gnu23","-Wno-old-style-declaration","-fzero-init-padding-bits=all","-fno-malloc-dce"});
    base.assembly = with_arch({"-fno-builtin-memcpy","-fno-builtin-memset","-fno-builtin-bzero","-specs=picolibc.specs","-ffunction-sections","-fdata-sections","-Wall","-Werror","-Wno-error=unused-function","-Wno-error=unused-variable","-Wno-error=unused-but-set-variable","-Wno-error=deprecated-declarations","-Wextra","-Wno-error=extra","-Wno-unused-parameter","-Wno-sign-compare","-Wno-enum-conversion","-gdwarf-4","-ggdb","-Og","-fno-shrink-wrap","-Wunused-but-set-variable=1","-fmacro-prefix-map=@PROJECT@=.","-fmacro-prefix-map=@IDF@=/IDF","-fstrict-volatile-bitfields","-fno-lto","-fno-jump-tables","-fno-tree-switch-conversion"});
    base.cxx = with_arch({"-fno-builtin-memcpy","-fno-builtin-memset","-fno-builtin-bzero","-specs=picolibc.specs","-fno-rtti","-ftrivial-auto-var-init=uninitialized","-fdiagnostics-color=always","-ffunction-sections","-fdata-sections","-Wall","-Werror","-Wno-error=unused-function","-Wno-error=unused-variable","-Wno-error=unused-but-set-variable","-Wno-error=deprecated-declarations","-Wextra","-Wno-error=extra","-Wno-unused-parameter","-Wno-sign-compare","-Wno-enum-conversion","-gdwarf-4","-ggdb","-Og","-fno-shrink-wrap","-Wunused-but-set-variable=1","-fmacro-prefix-map=@PROJECT@=.","-fmacro-prefix-map=@IDF@=/IDF","-fstrict-volatile-bitfields","-fno-lto","-fno-jump-tables","-fno-tree-switch-conversion","-std=gnu++26","-fno-exceptions","-fuse-cxa-atexit"});
    base.defines = {"-DESP_PLATFORM","-DIDF_VER=\"v6.3.0\"","-DSOC_MMU_PAGE_SIZE=CONFIG_MMU_PAGE_SIZE","-DSOC_XTAL_FREQ_MHZ=CONFIG_XTAL_FREQ","-D_GLIBCXX_HAVE_POSIX_SEMAPHORE","-D_GLIBCXX_USE_POSIX_SEMAPHORE","-D_GNU_SOURCE","-D_POSIX_READER_WRITER_LOCKS","-D__STDC_WANT_LIB_EXT1__=0"};
    if (bootloader) {
        base.defines.push_back("-DBOOTLOADER_BUILD=1");
        base.defines.push_back("-DNON_OS_BUILD=1");
        base.c.insert(base.c.begin(), "-fno-stack-protector");
        base.cxx.insert(base.cxx.begin(), "-fno-stack-protector");
    }
    base.includes = {"-I@CONFIG@"};
    if (bootloader) {
        // Bootloader components sometimes need private includes of deps (e.g. bootloader_support/private_include).
        for (const auto& c : build) {
            for (const auto& inc : c.priv_include_dirs) {
                std::string pth = idf_token(project.idf_root, comp_path(c, inc));
                base.includes.push_back("-I" + pth);
            }
        }
    }
    std::vector<idf::Unit> units;
    std::string uerr;
    if (!idf::make_units(build, project.requires_common, base, units, uerr, !bootloader)) {
        // keep going with empty units; build will fail later with clearer message
    }
    std::map<std::string, int> inc_idx, def_idx, flag_idx;
    auto intern = [](std::map<std::string,int>& idx, std::vector<std::vector<std::string>>& sets, const std::vector<std::string>& v){
        std::string key; for (auto& s:v){ key+=s; key.push_back('\n'); }
        auto it=idx.find(key); if(it!=idx.end()) return it->second;
        int id=(int)sets.size(); sets.push_back(v); idx[key]=id; return id;
    };
    std::map<std::string, std::vector<int>> members;
    for (auto& u : units) {
        if (!bootloader && u.component == main_component_name) continue;
        Unit outu;
        outu.src = idf_token(project.idf_root, u.src);
        outu.obj = u.obj.empty() ? ("obj/" + u.component + "/" + fs::u8path(u.src).filename().u8string() + ".o") : u.obj;
        if (outu.obj.rfind("obj/", 0) != 0) outu.obj = "obj/" + outu.obj;
        std::vector<std::string> inc, defs, flags;
        for (auto& pth : u.includes) inc.push_back(idf_token(project.idf_root, pth));
        for (auto& def : u.defines) defs.push_back(def);
        for (auto& f : u.flags) flags.push_back(f);
        auto dedup = [](std::vector<std::string>& v){ std::vector<std::string> o; std::set<std::string> seen; for(auto& x:v){ if(seen.insert(x).second) o.push_back(x);} v.swap(o); };
        dedup(inc); dedup(defs);
        outu.includes = intern(inc_idx, d.include_sets, inc);
        outu.defines = intern(def_idx, d.define_sets, defs);
        outu.flags = intern(flag_idx, d.flag_sets, flags);
        outu.cxx = (u.src.size() >= 4 && (u.src.rfind(".cpp")==u.src.size()-4 || u.src.rfind(".cc")==u.src.size()-3 || u.src.rfind(".cxx")==u.src.size()-4));
        int idx = (int)d.units.size();
        d.units.push_back(std::move(outu));
        members["lib" + u.component + ".a"].push_back(idx);
    }
    for (const auto& c : build) {
        std::string an = "lib" + c.name + ".a";
        if (!bootloader && c.name == main_component_name) {
            // project sources are compiled separately and archived as libmain.a
            Archive a; a.name = "libmain.a"; d.archives.push_back(std::move(a));
            continue;
        }
        auto it = members.find(an);
        if (it == members.end()) continue;
        Archive a; a.name = an; a.members = it->second; d.archives.push_back(std::move(a));
    }

    // Errcodes (+ units for generated .c files).
    for (const auto& c : build) {
        if (c.esp_err_headers.empty()) continue;
        Errcode e; e.component = c.name;
        bool has_esp_err = false;
        for (auto& h : c.esp_err_headers) {
            std::string t = idf_token(project.idf_root, h);
            if (t == "@IDF@/components/esp_common/include/esp_err.h") has_esp_err = true;
            e.headers.push_back(t);
        }
        if (!has_esp_err) e.context.push_back("@IDF@/components/esp_common/include/esp_err.h");
        d.errcodes.push_back(std::move(e));

        // generated source unit
        Unit eu;
        eu.src = "@BUILD@/esp_err_codes/" + c.name + "_esp_err_codes.c";
        eu.obj = "obj/esp_err_codes/" + c.name + "_esp_err_codes.c.o";
        // includes: config + all component public includes (errcode sources include component headers)
        std::vector<std::string> inc;
        inc.push_back("-I@CONFIG@");
        for (auto& pth : c.include_dirs) inc.push_back("-I" + idf_token(project.idf_root, comp_path(c, pth)));
        for (auto& pth : c.public_includes) inc.push_back("-I" + idf_token(project.idf_root, comp_path(c, pth)));
        for (auto& pth : c.priv_include_dirs) inc.push_back("-I" + idf_token(project.idf_root, comp_path(c, pth)));
        for (auto& dc : build) {
            for (auto& pth : dc.include_dirs) inc.push_back("-I" + idf_token(project.idf_root, comp_path(dc, pth)));
            for (auto& pth : dc.public_includes) inc.push_back("-I" + idf_token(project.idf_root, comp_path(dc, pth)));
        }
        std::vector<std::string> defs;
        for (auto& d0 : base.defines) defs.push_back(d0);
        eu.includes = intern(inc_idx, d.include_sets, inc);
        eu.defines = intern(def_idx, d.define_sets, defs);
        eu.flags = intern(flag_idx, d.flag_sets, base.c);
        eu.cxx = false;
        int idx = (int)d.units.size();
        d.units.push_back(std::move(eu));
        members["lib" + c.name + ".a"].push_back(idx);
    }

    // Fragments.
    for (const auto& c : build) {
        for (auto& f : c.ldfragments) push_unique(d.fragments, idf_token(project.idf_root, f));
    }

    // Ldgen library order (full, including duplicates).
    auto link_order = idf::ldgen_link_order(project, build);
    for (auto& it : link_order) {
        if (!it.has_archive) continue;
        if (it.kind == idf::LinkItemKind::Component) {
            d.ldgen_order.push_back("@BUILD@/lib/lib" + it.name + ".a");
        } else {
            // prebuilt - find path
            std::string path = it.name;
            for (auto& c : build) for (auto& pb : c.prebuilt) if (pb.name == it.name) path = idf_token(project.idf_root, pb.path);
            d.ldgen_order.push_back(path);
        }
    }

    // Main component flags for project_units.
    std::vector<std::string> main_inc, main_def, main_flags;
    // Main component flags for project_units (app only; bootloader main is compiled as a normal component).
    if (!bootloader) {
        std::set<std::string> seen_inc;
        auto add_inc = [&](const std::string& pth){ if(pth.empty()) return; std::string t = "-I" + idf_token(project.idf_root, pth); if(seen_inc.insert(t).second) main_inc.push_back(t); };
        add_inc("@CONFIG@");
        for (auto& c : build) {
            if (c.name != main_component_name) continue;
            for (auto& pth : c.include_dirs) add_inc(comp_path(c, pth));
            for (auto& pth : c.public_includes) add_inc(comp_path(c, pth));
            for (auto& pth : c.priv_include_dirs) add_inc(comp_path(c, pth));
            break;
        }
        for (auto& c : build) {
            for (auto& pth : c.include_dirs) add_inc(comp_path(c, pth));
            for (auto& pth : c.public_includes) add_inc(comp_path(c, pth));
        }
        for (auto& d : base.defines) main_def.push_back(d);
        main_flags = base.c;
        if (main_flags.empty()) main_flags = {"-mlongcalls","-fno-builtin-memcpy"};
        Unit mainu;
        mainu.includes = (int)d.include_sets.size(); d.include_sets.push_back(main_inc);
        mainu.defines = (int)d.define_sets.size(); d.define_sets.push_back(main_def);
        mainu.flags = (int)d.flag_sets.size(); d.flag_sets.push_back(main_flags);
        d.main = mainu;
    }

    // Link flags (base).
    const std::string idf_target_upper = upper_ascii(idf_target);
    d.link_flags = arch_flags;
    for (const char* f : {"-fno-builtin-memcpy","-fno-builtin-memset","-fno-builtin-bzero",
        "-specs=picolibc.specs","-D__STDC_WANT_LIB_EXT1__=0","-fno-rtti","-ftrivial-auto-var-init=uninitialized",
        "-nostartfiles","-fno-rtti","-Wl,--cref"}) d.link_flags.push_back(f);
    d.link_flags.push_back("-Wl,--defsym=IDF_TARGET_" + idf_target_upper + "=0");
    d.link_flags.push_back("-Wl,--Map=@BUILD@/@APP@.map");
    for (const char* f : {"-Wl,--no-warn-rwx-segments","-Wl,--orphan-handling=error","-Wl,--gc-sections","-Wl,--warn-common"}) d.link_flags.push_back(f);

    // Linker scripts (-T) and paths (-L) from components.
    std::vector<std::string> ldirs;
    auto add_ldir = [&](const std::string& p){ if (std::find(ldirs.begin(),ldirs.end(),p)==ldirs.end()) ldirs.push_back(p); };
    add_ldir(bootloader ? "-L@BUILD@/ld" : "-L@BUILD@/esp-idf/esp_system/ld");
    // collect scripts from components
    std::vector<std::string> script_names;
    for (const auto& c : build) {
        for (auto& s : c.linker_scripts) {
            std::string path = s;
            if (path.find("memory.ld.in") != std::string::npos) continue;
            if (path.find("sections.ld.in") != std::string::npos) continue;
            std::string dir = fs::u8path(path).parent_path().u8string();
            std::string base = fs::u8path(path).filename().u8string();
            add_ldir("-L" + idf_token(project.idf_root, dir));
            if (std::find(script_names.begin(), script_names.end(), base) == script_names.end()) script_names.push_back(base);
        }
    }
    // Some ROM scripts are added as -L but script names come from esp_rom target_linker_script (we got them).
    // Ensure memory/sections are linked.
    for (auto& n : {"memory.ld","sections.ld"}) {
        if (std::find(script_names.begin(), script_names.end(), n) == script_names.end()) script_names.push_back(n);
    }
    // Order scripts: peripheral/rom first (canonical), then any others, then memory/sections last.
    std::vector<std::string> ordered_scripts;
    auto add_script = [&](const std::string& name){
        if (std::find(ordered_scripts.begin(), ordered_scripts.end(), name) == ordered_scripts.end()) ordered_scripts.push_back(name);
    };
    std::vector<std::string> canonical = options.rom_ld;
    if (canonical.empty()) {
        const std::string p = idf_target;
        canonical = {
            p + ".peripherals.ld", p + ".rom.ld", p + ".rom.api.ld", p + ".rom.libgcc.ld",
            p + ".rom.newlib-data.ld", p + ".rom.newlib-funcs.ld", p + ".rom.heap.ld", p + ".rom.spiflash.ld"
        };
    }
    for (const auto& n : canonical) {
        if (std::find(script_names.begin(), script_names.end(), n) != script_names.end()) add_script(n);
    }
    std::vector<std::string> other_scripts;
    for (auto& s : script_names) {
        if (s=="memory.ld" || s=="sections.ld") continue;
        bool is_canon = false; for (const auto& n : canonical) if (s == n) is_canon = true;
        if (!is_canon) other_scripts.push_back(s);
    }
    const std::string mem_ld = bootloader ? "bootloader.memory.ld" : "memory.ld";
    const std::string sec_ld = bootloader ? "bootloader.sections.ld" : "sections.ld";
    add_script(mem_ld);
    add_script(sec_ld);
    for (auto& s : other_scripts) add_script(s);
    for (auto& s : ordered_scripts) { d.link_flags.push_back("-T"); d.link_flags.push_back(s); }

    d.link_paths = ldirs;

    // Link libs: start-group of all archives/prebuilts in ldgen walk order + end-group + system libs.
    d.link_libs.push_back("-Wl,--start-group");
    for (auto& it : link_order) {
        if (!it.has_archive) continue;
        std::string lib;
        if (it.kind == idf::LinkItemKind::Component) {
            lib = "@BUILD@/lib/lib" + it.name + ".a";
        } else {
            for (auto& c : build) for (auto& pb : c.prebuilt) if (pb.name == it.name) lib = idf_token(project.idf_root, pb.path);
            if (lib.empty() || lib == it.name) continue;
        }
        d.link_libs.push_back(lib);
    }
    // Component link options (-u, --wrap, --undefined) collected from build components.
    auto add_link_flag = [&](const std::string& f){
        if (f.empty()) return;
        if (f.find("$<") != std::string::npos) return;
        // skip plain lib names and component refs
        if (f == "c" || f == "m" || f == "gcc" || f == "stdc++" || f == "stdcpp_deps") return;
        if (f.rfind("-u", 0) == 0 || f.rfind("-Wl,", 0) == 0 || f.rfind("-l", 0) == 0) {
            d.link_libs.push_back(f);
        }
    };
    for (const auto& c : build) {
        for (const auto& o : c.link_options) add_link_flag(o);
        for (const auto& o : c.link_libraries) add_link_flag(o);
    }
    d.link_libs.push_back("-Wl,--end-group");
    // toolchain / cxx runtime
    d.link_libs.push_back("-lstdc++");
    d.link_libs.push_back("-lgcc");
    d.link_libs.push_back("-lc");
    d.link_libs.push_back("-lm");

    d.link_objects = {}; // no direct objects
    d.link_compiler = "g++";
    return d;
}

int Builder::build(Result& out) {
    Description app;
    Description bootloader;
    std::string error;
    const fs::path target_dir = fs::path(options_.target_dir);

    // Resolve ESP-IDF components for the app (arbitrary component sets).
    idf::Project proj;
    proj.idf_root = options_.idf_root;
    proj.project_dir = options_.project_dir;
    proj.main_dir = options_.main_dir;
    if (proj.main_dir.empty()) {
        const fs::path src = fs::path(options_.project_dir) / "src";
        const fs::path main = fs::path(options_.project_dir) / "main";
        std::error_code ec;
        if (fs::exists(src / "CMakeLists.txt", ec)) proj.main_dir = src.u8string();
        else if (fs::exists(main / "CMakeLists.txt", ec)) proj.main_dir = main.u8string();
        else proj.main_dir = src.u8string();
    }
    proj.target = options_.idf_target.empty() ? "esp32" : options_.idf_target;
    proj.arch = options_.arch.empty() ? "xtensa" : options_.arch;
    proj.idf_version = "v6.3.0";
    // Common component requirements for the app link. The arch component (xtensa/riscv)
    // must match the chip; the rest are shared across ESP-IDF targets.
    proj.requires_common = {"cxx","esp_libc","freertos","esp_hw_support","heap","log","soc","hal","esp_rom","esp_common","esp_system","esp_stdio", proj.arch};
    const std::string app_name = options_.app_name.empty() ? std::string("firmware") : options_.app_name;
    const fs::path out_dir = fs::path(options_.out_dir);

    // Application layout first (config is generated there).
    Layout app_layout;
    if (!prepare(out_dir, false, app_layout)) {
        say("не создана папка сборки " + out_dir.u8string());
        return 1;
    }
    layout_ = &app_layout;

    // Resolve components (two-pass): rough resolve for kconfig lists, configure, then real resolve.
    std::vector<cmake::Component> app_build;
    std::string rerr;
    bool generated = idf::resolve(proj, app_build, rerr);
    if (!generated) {
        say("ESP-IDF: не удалось разрешить компоненты приложения (" + rerr + ")");
        return 1;
    }
    {
        const std::string main_name = "main";
        app = generate_app_description(proj, app_build, main_name, options_);
        say("ESP-IDF: компоненты приложения разрешены (" + std::to_string(app_build.size()) + ")");
    }

    ConfigResult app_config;
    if (!configure(app, app_layout, app_config)) return 1;

    // Reload resolved config and regenerate description with real CONFIG_* values.
    if (generated) {
        std::string serr;
        proj.config.clear();
        if (cmake::load_config((app_layout.config / "sdkconfig.cmake").u8string(), proj.config, serr)) {
            std::vector<cmake::Component> real_build;
            std::string rerr2;
            if (idf::resolve(proj, real_build, rerr2)) {
                app_build = std::move(real_build);
                const std::string main_name = "main";
                app = generate_app_description(proj, app_build, main_name, options_);
                // re-run configure? kconfigs are the same; keep generated config
            }
        }
    }
    if (!errcodes(app, app_layout)) return 1;
    if (!write_file(app_layout.root / ("project_elf_src_" + proj.target + ".c"), "")) return 1;

    std::vector<Unit> main_units;
    if (!project_units(app, main_units)) return 1;
    if (main_units.empty()) {
        say("в проекте нет исходных файлов (src/**/*.c)");
        return 1;
    }
    std::vector<fs::path> project_objects;
    std::vector<fs::path> app_objects;
    if (!compile(app, app_layout, app.units, {}, {}, app_objects)) return 1;
    std::vector<fs::path> extra = {options_.main_dir.empty() ? fs::path(options_.project_dir) / "src"
                                                             : fs::path(options_.main_dir)};
    // Project headers from include/; lib/ is not built for ESP-IDF yet.
    std::error_code include_ec;
    const fs::path project_include = fs::path(options_.project_dir) / "include";
    if (fs::is_directory(project_include, include_ec)) extra.push_back(project_include);
    if (!compile(app, app_layout, main_units, extra, project_flags(), project_objects)) return 1;
    if (!archive(app, app_layout, app.units, project_objects)) return 1;
    if (!linker_scripts(app, app_layout, app_config)) return 1;
    if (!link(app, app_layout, app.units, app_name)) return 1;
    const fs::path app_elf = app_layout.root / (app_name + ".elf");
    const fs::path app_bin = app_layout.root / (app_name + ".bin");
    if (!image(app_config, true, app_elf, app_bin)) return 1;

    // Bootloader (generated from bootloader component closure).
    Layout boot_layout;
    if (!prepare(app_layout.root / "bootloader", true, boot_layout)) return 1;
    layout_ = &boot_layout;
    {
        idf::Project bproj = proj;
        bproj.bootloader = true;
        bproj.main_dir = (fs::path(options_.idf_root) / "components/bootloader/subproject/main").u8string();
        bproj.project_dir = options_.project_dir;
        bproj.requires_common = {"log", "esp_rom", "esp_common", "esp_hw_support", "esp_libc"};
        // Arch component is implicit in IDF build system.
        if (!proj.arch.empty()) bproj.requires_common.push_back(proj.arch);
        // Seed from the real bootloader subproject COMPONENTS list.
        const fs::path boot_cmake = fs::path(options_.idf_root) / "components/bootloader/subproject/CMakeLists.txt";
        bproj.components = parse_cmake_component_list(boot_cmake);
        if (bproj.components.empty()) {
            // Fallback seed: at least main + common.
            bproj.components = {"main"};
        }
        // Use app config as base for resolution (real CONFIG_* values).
        std::vector<cmake::Component> boot_build;
        std::string berr;
        if (!idf::resolve(bproj, boot_build, berr)) {
            say("ESP-IDF: не удалось разрешить компоненты бутлоадера (" + berr + ")");
            return 1;
        }
        bootloader = generate_app_description(bproj, boot_build, "main", options_, true);
        say("ESP-IDF: компоненты бутлоадера разрешены (" + std::to_string(boot_build.size()) + ")");
    }
    ConfigResult boot_config;
    if (!configure(bootloader, boot_layout, boot_config)) return 1;
    if (!errcodes(bootloader, boot_layout)) return 1;
    if (!write_file(boot_layout.root / ("project_elf_src_" + proj.target + ".c"), "")) return 1;
    std::vector<fs::path> boot_objects;
    if (!compile(bootloader, boot_layout, bootloader.units, {}, {}, boot_objects)) return 1;
    if (!archive(bootloader, boot_layout, bootloader.units, {})) return 1;
    if (!linker_scripts(bootloader, boot_layout, boot_config)) return 1;
    if (!link(bootloader, boot_layout, bootloader.units, "bootloader")) return 1;
    const fs::path boot_elf = boot_layout.root / "bootloader.elf";
    const fs::path boot_bin = boot_layout.root / "bootloader.bin";
    if (!image(boot_config, false, boot_elf, boot_bin)) return 1;

    layout_ = &app_layout;

    // Partition table: the project's CSV or the single-app default of the IDF tree.
    std::string csv_path = (fs::path(options_.idf_root) / "components/partition_table/partitions_singleapp.csv").u8string();
    if (app_config.value("PARTITION_TABLE_CUSTOM") == "y") {
        const std::string name = app_config.value("PARTITION_TABLE_CUSTOM_FILENAME");
        csv_path = (fs::path(options_.project_dir) / (name.empty() ? "partitions.csv" : name)).u8string();
    } else {
        std::error_code ec;
        const fs::path own = fs::path(options_.project_dir) / "partitions.csv";
        if (fs::exists(own, ec)) csv_path = own.u8string();
    }
    std::string csv;
    if (!read_file(csv_path, csv)) {
        say("не прочитана таблица разделов " + csv_path);
        return 1;
    }
    esp::partition::Options table_options;
    table_options.quiet = true;
    table_options.verify = true;
    table_options.md5 = true;
    const std::string table_offset = app_config.value("PARTITION_TABLE_OFFSET");
    table_options.offset = static_cast<std::uint32_t>(
        std::strtoul(table_offset.empty() ? "0x8000" : table_offset.c_str(), nullptr, 0));
    const std::string boot_offset = app_config.value("BOOTLOADER_OFFSET_IN_FLASH");
    table_options.primary_bootloader_offset =
        static_cast<std::int64_t>(std::strtoll(boot_offset.empty() ? "0x1000" : boot_offset.c_str(), nullptr, 0));
    table_options.flash_size = app_config.value("ESPTOOLPY_FLASHSIZE");
    std::vector<std::uint8_t> table;
    bool table_is_text = false;
    std::string table_error;
    const auto quiet_log = [](const std::string&, bool) {};
    if (!esp::partition::convert(std::vector<std::uint8_t>(csv.begin(), csv.end()), table_options, quiet_log, table,
                                 table_is_text, table_error)) {
        say(table_error);
        return 1;
    }
    const fs::path partitions = app_layout.root / "partition_table" / "partition-table.bin";
    if (!write_bytes(partitions, table)) return 1;

    std::string app_offset = "0x10000";
    {
        esp::partition::Selector selector;
        selector.type = "app";
        selector.subtype = "factory";
        std::string line;
        if (esp::partition::partition_info(table, table_options, selector, {"offset"}, line, table_error) && !line.empty()) {
            app_offset = line;
        }
    }

    const std::string mode = app_config.value("ESPTOOLPY_FLASHMODE");
    const std::string freq = app_config.value("ESPTOOLPY_FLASHFREQ");
    const std::string size = app_config.value("ESPTOOLPY_FLASHSIZE");
    std::string flash_args = "--flash-mode " + (mode.empty() ? std::string("dio") : mode) + " --flash-freq " +
                             (freq.empty() ? std::string("40m") : freq) + " --flash-size " +
                             (size.empty() ? std::string("2MB") : size) + "\n";
    flash_args += "0x1000 bootloader/bootloader.bin\n";
    flash_args += "0x8000 partition_table/partition-table.bin\n";
    flash_args += app_offset + " " + app_name + ".bin\n";
    {
        esp::partition::Selector selector;
        selector.type = "app";
        selector.subtype = "factory";
        std::string size_text;
        std::error_code ec;
        const std::uintmax_t bin_size = fs::file_size(app_bin, ec);
        if (esp::partition::partition_info(table, table_options, selector, {"size"}, size_text, table_error) &&
            !size_text.empty() && !ec) {
            const std::uintmax_t slot = std::strtoull(size_text.c_str(), nullptr, 0);
            if (bin_size > slot) {
                say("образ приложения больше раздела: переполнен на " + std::to_string(bin_size - slot) + " байт");
                return 1;
            }
        }
    }
    const fs::path flash_args_path = app_layout.root / "flash_args";
    if (!write_file(flash_args_path, flash_args)) return 1;
    say(flash_args);

    out.elf = app_elf.u8string();
    out.bin = app_bin.u8string();
    out.map = (app_layout.root / (app_name + ".map")).u8string();
    out.bootloader = boot_bin.u8string();
    out.partitions = partitions.u8string();
    out.flash_args = flash_args_path.u8string();
    return 0;
}

} // namespace

int build(const Options& options, const job::Log& log, Result& out) {
    Builder builder(options, log);
    return builder.build(out);
}

} // namespace espbuild
