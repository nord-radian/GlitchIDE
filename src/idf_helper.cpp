// Stands in for the Python interpreter that ESP-IDF's CMake build calls (the PYTHON variable).
// It runs the same steps in C++: the version probe, kconfig source lists, kconfgen outputs,
// ldgen and the app image. Anything else is reported as unsupported.

#include <cctype>
#include <cstdio>
#include <ctime>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <regex>
#ifndef _WIN32
#include <sys/wait.h>
#endif
#include <cstdio>
#include <sstream>
#include <string>
#include <vector>

#include "esp_efuse.hpp"
#include "esp_errcodes.hpp"
#include "esp_image.hpp"
#include "esp_partition.hpp"
#include "kconfig.hpp"
#include "kconfig_config.hpp"
#include "kconfig_eval.hpp"
#include "kconfig_header.hpp"
#include "json.hpp"
#include "ldgen.hpp"

namespace fs = std::filesystem;

namespace {

using Env = std::vector<std::pair<std::string, std::string>>;

bool fail(const std::string& msg) {
    std::cerr << "idf-helper: " << msg << "\n";
    return false;
}

std::string read_file(const std::string& path, bool& ok) {
    std::ifstream in(path, std::ios::binary);
    ok = static_cast<bool>(in);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// Flat JSON object of strings, as written in config.env.
bool parse_env_json(const std::string& text, Env& out) {
    std::size_t p = 0;
    auto skip = [&] { while (p < text.size() && std::isspace(static_cast<unsigned char>(text[p]))) ++p; };
    auto str = [&](std::string& s) -> bool {
        skip();
        if (p >= text.size() || text[p] != '"') return false;
        ++p;
        s.clear();
        while (p < text.size() && text[p] != '"') {
            if (text[p] == '\\' && p + 1 < text.size()) ++p;
            s += text[p++];
        }
        if (p >= text.size()) return false;
        ++p;
        return true;
    };
    skip();
    if (p >= text.size() || text[p] != '{') return false;
    ++p;
    while (true) {
        skip();
        if (p < text.size() && text[p] == '}') return true;
        std::string k, v;
        if (!str(k)) return false;
        skip();
        if (p >= text.size() || text[p] != ':') return false;
        ++p;
        if (!str(v)) return false;
        out.push_back({k, v});
        skip();
        if (p < text.size() && text[p] == ',') ++p;
    }
}

void set_env(Env& env, const std::string& name, const std::string& value) {
    for (auto& kv : env) {
        if (kv.first == name) {
            kv.second = value;
            return;
        }
    }
    env.push_back({name, value});
}

std::string env_value(const Env& env, const std::string& name) {
    for (const auto& kv : env) {
        if (kv.first == name) return kv.second;
    }
    return "";
}

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == sep) {
            if (!cur.empty()) out.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

std::string lower_text(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool write_file(const std::string& path, const std::string& text) {
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    std::ofstream out(path, std::ios::binary);
    if (!out) return fail("не записан " + path);
    out << text;
    return true;
}

// Renames as kconfgen loads them: the root sdkconfig.rename first, then the component ones from the environment.
bool load_all_renames(const std::string& root_rename, const Env& env, kconfig::Renames& renames, std::string& err) {
    std::vector<std::string> paths;
    if (!root_rename.empty() && fs::exists(root_rename)) paths.push_back(root_rename);
    for (const std::string& p : split(env_value(env, "COMPONENT_SDKCONFIG_RENAMES"), ';')) {
        if (fs::exists(p)) paths.push_back(p);
    }
    return kconfig::load_renames(paths, renames, err);
}

bool evaluate_tree(const std::string& kconfig_root, const Env& env, kconfig::Database& db, kconfig::Values& values,
                   const std::map<std::string, std::string>& user, std::string& err) {
    const std::string srctree = fs::path(kconfig_root).parent_path().string();
    if (!kconfig::parse(kconfig_root, srctree, env, db, err)) return false;
    return kconfig::evaluate(db, env, values, err, user);
}

// prepare_kconfig_files.py: writes the `source "..."` lists for the component Kconfig files.
int prepare_kconfig_files(const Env& env, const std::string& list_separator) {
    struct Target {
        const char* var;
        const char* file;
    };
    const std::vector<std::pair<std::string, std::string>> pairs = {
        {"COMPONENT_KCONFIGS", "COMPONENT_KCONFIGS_SOURCE_FILE"},
        {"COMPONENT_KCONFIGS_PROJBUILD", "COMPONENT_KCONFIGS_PROJBUILD_SOURCE_FILE"},
        {"COMPONENT_KCONFIGS_EXCLUDED", "COMPONENT_KCONFIGS_EXCLUDED_SOURCE_FILE"},
        {"COMPONENT_KCONFIGS_PROJBUILD_EXCLUDED", "COMPONENT_KCONFIGS_PROJBUILD_EXCLUDED_SOURCE_FILE"},
    };
    for (const auto& [var, file_var] : pairs) {
        const std::string target = env_value(env, file_var);
        if (target.empty()) continue;
        std::string list = env_value(env, var);
        if (list.size() >= 2 && list.front() == '"' && list.back() == '"') list = list.substr(1, list.size() - 2);
        std::string content;
        const std::vector<std::string> items = list.empty() ? std::vector<std::string>{} : split(list, list_separator[0]);
        for (std::size_t i = 0; i < items.size(); ++i) {
            content += (i ? "\n" : "") + std::string("source \"") + items[i] + "\"";
        }
        bool ok = false;
        const std::string old = read_file(target, ok);
        if (!ok || old != content) {
            if (!write_file(target, content)) return 1;
        }
    }
    return 0;
}

// kconfgen: header, cmake and json outputs; sdkconfig is read, not rewritten.
int run_kconfgen(const std::vector<std::string>& args) {
    std::string list_sep = ";";
    std::string kconfig_root, root_rename, config_path;
    std::vector<std::string> defaults;
    std::vector<std::pair<std::string, std::string>> outputs;  // type, path
    Env env;
    std::string env_file;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto next = [&]() -> std::string { return i + 1 < args.size() ? args[++i] : std::string(); };
        if (a == "--list-separator") list_sep = next();
        else if (a == "--kconfig") kconfig_root = next();
        else if (a == "--sdkconfig-rename") root_rename = next();
        else if (a == "--config") config_path = next();
        else if (a == "--defaults") defaults.push_back(next());
        else if (a == "--env") {
            const std::string kv = next();
            const std::size_t eq = kv.find('=');
            if (eq != std::string::npos) set_env(env, kv.substr(0, eq), kv.substr(eq + 1));
        } else if (a == "--env-file") env_file = next();
        else if (a == "--output") {
            const std::string type = next();
            outputs.push_back({type, next()});
        } else {
            return fail("kconfgen: неизвестный аргумент " + a) ? 0 : 2;
        }
    }
    if (!env_file.empty()) {
        bool ok = false;
        const std::string text = read_file(env_file, ok);
        Env from_file;
        if (!ok || !parse_env_json(text, from_file)) return fail("не прочитан env-файл " + env_file) ? 0 : 2;
        for (const auto& kv : from_file) set_env(env, kv.first, kv.second);
    }
    (void)list_sep;
    kconfig::Renames renames;
    std::string err;
    if (!load_all_renames(root_rename, env, renames, err)) return fail(err) ? 0 : 2;
    std::map<std::string, std::string> user;
    for (const std::string& d : defaults) {
        if (fs::exists(d) && !kconfig::load_config(d, &renames, user, err)) return fail(err) ? 0 : 2;
    }
    if (!config_path.empty() && fs::exists(config_path) && !kconfig::load_config(config_path, &renames, user, err)) {
        return fail(err) ? 0 : 2;
    }
    kconfig::Database db;
    kconfig::Values values;
    if (!evaluate_tree(kconfig_root, env, db, values, user, err)) return fail(err) ? 0 : 2;

    const std::string idf_version = env_value(env, "IDF_VERSION");
    for (const auto& [type, path] : outputs) {
        if (type == "header") {
            const std::string heading = "/*\n * Automatically generated file. DO NOT EDIT.\n * Espressif IoT Development Framework (ESP-IDF) " +
                                        idf_version + " Configuration Header\n */\n#pragma once\n";
            if (!write_file(path, kconfig::autoconf_header(db, values, heading, &renames))) return 1;
        } else if (type == "cmake") {
            const std::string heading =
                "#\n# Automatically generated file. DO NOT EDIT.\n# Espressif IoT Development Framework (ESP-IDF) Configuration cmake include file\n#\n";
            if (!write_file(path, kconfig::cmake_include(db, values, heading, &renames))) return 1;
        } else if (type == "json") {
            if (!write_file(path, kconfig::json_values(db, values))) return 1;
        } else if (type == "json_menus") {
            // The menu tree is only read by menuconfig tools, not by the build; not generated yet.
        } else if (type == "config") {
            // The project's sdkconfig is not rewritten: the build uses the generated headers and cmake file.
        } else {
            return fail("kconfgen: вывод " + type + " не поддерживается") ? 0 : 2;
        }
    }
    return 0;
}

// ldgen.py: the linker script from the fragment files and the libraries of the build.
int run_ldgen(const std::vector<std::string>& args) {
    std::string config_path, fragments_list, input, output, kconfig_root, env_file, libraries_list;
    Env env;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto next = [&]() -> std::string { return i + 1 < args.size() ? args[++i] : std::string(); };
        if (a == "--config") config_path = next();
        else if (a == "--fragments-list-file") fragments_list = next();
        else if (a == "--input") input = next();
        else if (a == "--output") output = next();
        else if (a == "--kconfig") kconfig_root = next();
        else if (a == "--env-file") env_file = next();
        else if (a == "--libraries-file") libraries_list = next();
        else if (a == "--env") {
            const std::string kv = next();
            const std::size_t eq = kv.find('=');
            if (eq != std::string::npos) set_env(env, kv.substr(0, eq), kv.substr(eq + 1));
        } else if (a == "--objdump" || a == "--list-separator" || a == "--mutable-libraries-file") {
            next();
        }
    }
    if (!env_file.empty()) {
        bool ok = false;
        const std::string text = read_file(env_file, ok);
        Env from_file;
        if (!ok || !parse_env_json(text, from_file)) return fail("не прочитан env-файл " + env_file) ? 0 : 2;
        for (const auto& kv : from_file) set_env(env, kv.first, kv.second);
    }
    std::string err;
    kconfig::Renames renames;
    const std::string root_rename = (fs::path(kconfig_root).parent_path() / "sdkconfig.rename").string();
    if (!load_all_renames(root_rename, env, renames, err)) return fail(err) ? 0 : 2;
    std::map<std::string, std::string> user;
    if (!kconfig::load_config(config_path, &renames, user, err)) return fail(err) ? 0 : 2;
    kconfig::Database db;
    kconfig::Values values;
    if (!evaluate_tree(kconfig_root, env, db, values, user, err)) return fail(err) ? 0 : 2;
    auto cond = [&](const std::string& expr, bool& value, std::string& e) {
        const int t = kconfig::evaluate_expression(db, values, expr);
        if (t == 1) {
            e = "условие дало m";
            return false;
        }
        value = t == 2;
        return true;
    };

    ldgen::Generation gen;
    bool ok = false;
    const std::string list = read_file(fragments_list, ok);
    if (!ok) return fail("не открыт список фрагментов " + fragments_list) ? 0 : 2;
    for (const std::string& path : split(list, '\n')) {
        std::vector<ldgen::Fragment> frags;
        if (!ldgen::parse_fragment_file(path, cond, frags, err)) return fail(err) ? 0 : 2;
        if (!gen.add_fragments(frags, err)) return fail(err) ? 0 : 2;
    }
    std::vector<ldgen::Library> libs;
    const std::string libtext = read_file(libraries_list, ok);
    if (!ok) return fail("не открыт список библиотек " + libraries_list) ? 0 : 2;
    for (const std::string& path : split(libtext, '\n')) {
        ldgen::Library lib;
        if (!ldgen::read_library(path, lib, err)) return fail(err) ? 0 : 2;
        libs.push_back(std::move(lib));
    }
    bool non_contiguous = false;
    if (!cond("SOC_MEM_NON_CONTIGUOUS_SRAM", non_contiguous, err)) return fail(err) ? 0 : 2;
    ldgen::Commands commands;
    if (!gen.generate(libs, non_contiguous, commands, err)) return fail(err) ? 0 : 2;
    std::string text;
    if (!ldgen::fill_template(input, commands, text, err)) return fail(err) ? 0 : 2;
    return write_file(output, text) ? 0 : 1;
}

// python -m esptool ... elf2image: the app image of an ELF file.
int elf2image(const std::vector<std::string>& args) {
    esp::ImageOptions opts;
    std::string input, output;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto next = [&]() -> std::string { return i + 1 < args.size() ? args[++i] : std::string(); };
        if (a == "--flash-mode") {
            const std::string m = next();
            opts.flash_mode = m == "qio" ? 0 : m == "qout" ? 1 : m == "dio" ? 2 : 3;
        } else if (a == "--flash-freq") {
            const std::string f = next();
            const int freq = f == "80m" ? 0xF : f == "40m" ? 0x0 : f == "26m" ? 0x1 : 0x2;
            opts.flash_size_freq = static_cast<std::uint8_t>((opts.flash_size_freq & 0xF0) | freq);
        } else if (a == "--flash-size") {
            const std::string s = next();
            const int size = s == "1MB" ? 0 : s == "2MB" ? 1 : s == "4MB" ? 2 : s == "8MB" ? 3 : s == "16MB" ? 4 : 1;
            opts.flash_size_freq = static_cast<std::uint8_t>((size << 4) | (opts.flash_size_freq & 0x0F));
        } else if (a == "--elf-sha256-offset") {
            opts.elf_sha256_offset = static_cast<std::uint32_t>(std::strtoul(next().c_str(), nullptr, 0));
        } else if (a == "--min-rev-full") {
            opts.min_rev_full = static_cast<std::uint16_t>(std::strtoul(next().c_str(), nullptr, 0));
        } else if (a == "--max-rev-full") {
            opts.max_rev_full = static_cast<std::uint16_t>(std::strtoul(next().c_str(), nullptr, 0));
        } else if (a == "-o" || a == "--output") {
            output = next();
        } else if (a == "--flash-mmu-page-size" || a == "--chip") {
            next();
        } else if (!a.empty() && a[0] != '-') {
            input = a;
        }
    }
    std::string err;
    std::vector<esp::Segment> segments;
    std::uint32_t entry = 0;
    if (!esp::read_elf_segments(input, segments, entry, err)) return fail(err) ? 0 : 2;
    if (opts.elf_sha256_offset != 0 && !esp::file_sha256(input, opts.elf_sha256, err)) return fail(err) ? 0 : 2;
    std::vector<std::uint8_t> image;
    if (!esp::make_esp32_image(segments, entry, opts, image, err)) return fail(err) ? 0 : 2;
    std::ofstream out(output, std::ios::binary);
    if (!out) return fail("не записан " + output) ? 0 : 1;
    out.write(reinterpret_cast<const char*>(image.data()), static_cast<std::streamsize>(image.size()));
    return 0;
}

// `--name=value` is the same as `--name value`, as argparse accepts both.
std::vector<std::string> normalize(const std::vector<std::string>& args) {
    std::vector<std::string> out;
    for (const std::string& a : args) {
        const std::size_t eq = a.find('=');
        if (a.rfind("--", 0) == 0 && eq != std::string::npos) {
            out.push_back(a.substr(0, eq));
            out.push_back(a.substr(eq + 1));
        } else {
            out.push_back(a);
        }
    }
    return out;
}

// gen_esp32part.py: partition table CSV to binary (and back), same options as the Python tool.
int gen_esp32part(const std::vector<std::string>& args) {
    esp::partition::Options opt;
    std::vector<std::string> positional;
    auto to_int = [](const std::string& v) { return static_cast<long long>(std::strtoll(v.c_str(), nullptr, 0)); };
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto next = [&]() -> std::string { return i + 1 < args.size() ? args[++i] : std::string(); };
        if (a == "--") {
            for (std::size_t k = i + 1; k < args.size(); ++k) positional.push_back(args[k]);
            break;
        }
        if (a == "-q" || a == "--quiet") opt.quiet = true;
        else if (a == "-o" || a == "--offset") opt.offset = static_cast<std::uint32_t>(to_int(next()));
        else if (a == "--primary-bootloader-offset") opt.primary_bootloader_offset = to_int(next());
        else if (a == "--recovery-bootloader-offset") opt.recovery_bootloader_offset = to_int(next());
        else if (a == "--secure") {
            const std::string v = i + 1 < args.size() ? lower_text(args[i + 1]) : "";
            if (v == "v1" || v == "v2") {
                opt.secure = v;
                ++i;
            } else {
                opt.secure = "v1";
            }
        } else if (a == "--disable-md5sum") opt.md5 = false;
        else if (a == "--no-verify") opt.verify = false;
        else if (a == "-v" || a == "--verify") {}
        else if (a == "--flash-size") opt.flash_size = next();
        else if (a == "--extra-partition-subtypes") {
            while (i + 1 < args.size() && args[i + 1].rfind("-", 0) != 0) opt.extra_subtypes.push_back(args[++i]);
        } else if (a.rfind("-", 0) == 0 && a != "-") {
            std::cerr << "gen_esp32part: неизвестный аргумент " << a << "\n";
            return 2;
        } else {
            positional.push_back(a);
        }
    }
    if (positional.empty()) {
        std::cerr << "gen_esp32part: не указан входной файл\n";
        return 2;
    }
    std::vector<std::uint8_t> input;
    if (positional[0] == "-") {
        input.assign(std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>());
    } else {
        std::ifstream in(positional[0], std::ios::binary);
        if (!in) {
            std::cerr << "gen_esp32part: не открыт " << positional[0] << "\n";
            return 2;
        }
        input.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    const std::string output = positional.size() > 1 ? positional[1] : "-";
    auto log = [](const std::string& message, bool) { std::cerr << message << "\n"; };
    std::vector<std::uint8_t> bytes;
    bool is_text = false;
    std::string err;
    if (!esp::partition::convert(input, opt, log, bytes, is_text, err)) {
        std::cerr << err << "\n";
        return 2;
    }
    if (output == "-") {
        std::cout.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        return 0;
    }
    std::error_code ec;
    fs::create_directories(fs::path(output).parent_path().empty() ? fs::path(".") : fs::path(output).parent_path(), ec);
    std::ofstream out(output, std::ios::binary);
    if (!out) return fail("не записан " + output) ? 0 : 1;
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return 0;
}

// parttool.py get_partition_info: the requested fields of the partitions in a partition table file.
// Other parttool commands work with a device and are not handled here.
int parttool(const std::vector<std::string>& args) {
    esp::partition::Options opt;
    esp::partition::Selector sel;
    std::string table_file;
    std::vector<std::string> info;
    bool is_info_command = false;
    auto to_int = [](const std::string& v) { return static_cast<long long>(std::strtoll(v.c_str(), nullptr, 0)); };
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto next = [&]() -> std::string { return i + 1 < args.size() ? args[++i] : std::string(); };
        if (a == "get_partition_info") is_info_command = true;
        else if (a == "-q" || a == "--quiet") opt.quiet = true;
        else if (a == "--partition-table-offset") opt.offset = static_cast<std::uint32_t>(to_int(next()));
        else if (a == "--primary-bootloader-offset") opt.primary_bootloader_offset = to_int(next());
        else if (a == "--recovery-bootloader-offset") opt.recovery_bootloader_offset = to_int(next());
        else if (a == "--partition-table-file") table_file = next();
        else if (a == "--partition-name") sel.name = next();
        else if (a == "--partition-type") sel.type = next();
        else if (a == "--partition-subtype") sel.subtype = next();
        else if (a == "--partition-boot-default") sel.boot_default = true;
        else if (a == "--part_list") sel.part_list = true;
        else if (a == "--info") {
            while (i + 1 < args.size() && args[i + 1].rfind("-", 0) != 0 && args[i + 1] != "get_partition_info") info.push_back(args[++i]);
        } else if (a == "--extra-partition-subtypes") {
            while (i + 1 < args.size() && args[i + 1].rfind("-", 0) != 0 && args[i + 1] != "get_partition_info") {
                opt.extra_subtypes.push_back(args[++i]);
            }
        }
    }
    if (!is_info_command) {
        std::cerr << "parttool: команда требует подключения к плате и не поддерживается\n";
        return 2;
    }
    if (info.empty()) info = {"offset", "size"};
    if (table_file.empty()) {
        std::cerr << "parttool: нужен --partition-table-file\n";
        return 2;
    }
    bool ok = false;
    const std::string text = read_file(table_file, ok);
    if (!ok) {
        std::cerr << "parttool: не открыт " << table_file << "\n";
        return 1;
    }
    const std::vector<std::uint8_t> table(text.begin(), text.end());
    std::string line, err;
    if (!esp::partition::partition_info(table, opt, sel, info, line, err)) {
        std::cerr << err << "\n";
        return 1;
    }
    if (!line.empty()) std::cout << line << "\n";
    return 0;
}

std::string to_hex(unsigned long long v) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "0x%llx", v);
    return buf;
}

// gen_gdbinit.py: the gdb commands that load the ROM ELF files of a target, chosen by the ROM build date.
int gen_gdbinit(const std::string& script_path, const std::vector<std::string>& args) {
    if (args.size() != 1) {
        std::cerr << "ValueError: Please pass only one argument (target).\n";
        return 1;
    }
    const std::string target = args[0];
    const char* dir_env = std::getenv("ESP_ROM_ELF_DIR");
    if (!dir_env || !*dir_env) {
        std::cerr << "OSError: ESP_ROM_ELF_DIR environment variable is not defined. Please try to run IDF \"install\" and \"export\" scripts.\n";
        return 1;
    }
    std::string rom_dir = dir_env;
    for (char& c : rom_dir) {
        if (c == '\\') c = '/';
    }
    bool ok = false;
    const std::string text = read_file((fs::path(script_path).parent_path() / "roms.json").string(), ok);
    json::Value roms;
    std::string err;
    if (!ok || !json::parse(text, roms, err)) {
        std::cerr << "roms.json: " << (ok ? err : "не открыт") << "\n";
        return 1;
    }
    const json::Value* list = roms.find(target);
    if (!list) {
        std::cout << "echo Warning: ROM ELF is not supported yet for \"" << target << "\".\\n\n\n";
        return 0;
    }
    const std::string base = "  ";
    auto indent = [](const std::string& s, const std::string& prefix) { return prefix + s; };
    std::vector<std::string> r = {"", "# Load " + target + " ROM ELF symbols", "define target hookpost-remote", "set confirm off"};
    const std::size_t n = list->items.size();
    for (std::size_t i = 1; i <= n; ++i) {
        const json::Value& k = list->items[i - 1];
        std::string indent_str;
        for (std::size_t d = 0; d < i; ++d) indent_str += base;
        const long long rev = static_cast<long long>(k.find("rev") ? k.find("rev")->number : 0);
        const std::string rom_file = target + "_rev" + std::to_string(rev) + "_rom.elf";
        const std::string rom_path = (rom_dir.empty() || rom_dir.back() == '/') ? rom_dir + rom_file : rom_dir + "/" + rom_file;
        const std::string date_str = k.text("build_date_str");
        const unsigned long long date_addr = std::strtoull(k.text("build_date_str_addr").c_str(), nullptr, 16);
        r.push_back(indent("# if $_streq((char *) " + to_hex(date_addr) + ", \"" + date_str + "\")", indent_str));
        std::string cond = "if ";
        for (std::size_t off = 0; off < date_str.size(); off += 4) {
            unsigned long long value = 0;
            const std::string chunk = date_str.substr(off, 4);
            for (std::size_t b = 0; b < chunk.size(); ++b) {
                value |= static_cast<unsigned long long>(static_cast<unsigned char>(chunk[b])) << (8 * b);
            }
            if (off) cond += " && ";
            cond += "(*(int*) " + to_hex(date_addr + off) + ") == " + to_hex(value);
        }
        r.push_back(indent(cond, indent_str));
        r.push_back(indent("add-symbol-file " + rom_path, indent_str + base));
        r.push_back(indent("else", indent_str));
        if (i == n) {
            r.push_back(indent("echo Warning: Unknown " + target + " ROM revision.\\n", indent_str + base));
        }
    }
    for (std::size_t i = n; i > 0; --i) {
        std::string ind;
        for (std::size_t d = 0; d < i; ++d) ind += base;
        r.push_back(indent("end", ind));
    }
    r.push_back("set confirm on");
    r.push_back("end");
    std::string out;
    for (std::size_t i = 0; i < r.size(); ++i) out += (i ? "\n" : "") + r[i];
    std::cout << out.substr(1) << "\n";
    return 0;
}

// Runs a command and returns its exit status and stdout (the Python tool's run_cmd_check_output).
bool run_capture(const std::vector<std::string>& argv, int& status, std::string& out) {
    std::string cmd;
    for (const std::string& a : argv) {
#ifdef _WIN32
        std::string q = "\"";
        for (char c : a) {
            if (c == '"') q += "\\\"";
            else q += c;
        }
        cmd += (cmd.empty() ? "" : " ") + q + "\"";
#else
        std::string q = "'";
        for (char c : a) {
            if (c == '\'') q += "'\\''";
            else q += c;
        }
        cmd += (cmd.empty() ? "" : " ") + q + "'";
#endif
    }
#ifdef _WIN32
    FILE* pipe = _popen(cmd.c_str(), "r");
#else
    FILE* pipe = popen(cmd.c_str(), "r");
#endif
    if (!pipe) return false;
    char buf[4096];
    std::size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof buf, pipe)) > 0) out.append(buf, n);
#ifdef _WIN32
    status = _pclose(pipe);
#else
    const int rc = pclose(pipe);
    status = WIFEXITED(rc) ? WEXITSTATUS(rc) : 1;
#endif
    return true;
}

std::string current_platform() {
#if defined(_WIN32)
    return "win64";
#else
    std::string machine;
    int status = 0;
    if (run_capture({"uname", "-m"}, status, machine) && status == 0) {
        while (!machine.empty() && (machine.back() == '\n' || machine.back() == ' ')) machine.pop_back();
        if (machine == "x86_64") return "linux-amd64";
        if (machine == "aarch64") return "linux-arm64";
    }
    return "linux-amd64";
#endif
}

// Python's re.sub replacement (\1 style) to std::regex_replace ($1 style).
std::string python_replacement(const std::string& r) {
    std::string out;
    for (std::size_t i = 0; i < r.size(); ++i) {
        if (r[i] == '\\' && i + 1 < r.size() && std::isdigit(static_cast<unsigned char>(r[i + 1]))) {
            out += '$';
            out += r[++i];
        } else if (r[i] == '$') {
            out += "$$";
        } else {
            out += r[i];
        }
    }
    return out;
}

// idf_tools.py: check-tool-supported / get-tool-supported-versions, using tools.json next to the script.
int idf_tools(const std::string& script_path, const std::vector<std::string>& args) {
    if (args.empty()) return 2;
    const std::string sub = args[0];
    std::string tool_name, exec_path;
    for (std::size_t i = 1; i + 1 < args.size(); i += 2) {
        if (args[i] == "--tool-name") tool_name = args[i + 1];
        else if (args[i] == "--exec-path") exec_path = args[i + 1];
    }
    if (sub != "check-tool-supported" && sub != "get-tool-supported-versions") {
        std::cerr << "idf_tools.py: команда " << sub << " не поддерживается\n";
        return 2;
    }
    bool ok = false;
    const std::string text = read_file((fs::path(script_path).parent_path() / "tools.json").string(), ok);
    json::Value root;
    std::string err;
    if (!ok || !json::parse(text, root, err)) {
        std::cerr << "Failed to load tools.json\n";
        return 1;
    }
    const json::Value* tools = root.find("tools");
    if (!tools) return 1;
    const json::Value* tool = nullptr;
    for (const json::Value& t : tools->items) {
        if (t.text("name") == tool_name) tool = &t;
    }
    if (!tool) return 0;
    std::vector<std::string> versions;
    const json::Value* vlist = tool->find("versions");
    if (vlist) {
        for (const json::Value& v : vlist->items) versions.push_back(v.text("name"));
    }
    if (sub == "get-tool-supported-versions") {
        std::cout << "[";
        for (std::size_t i = 0; i < versions.size(); ++i) std::cout << (i ? ", " : "") << "'" << versions[i] << "'";
        std::cout << "]\n";
        return 0;
    }
    // Platform overrides replace the version command and the regular expressions.
    std::vector<std::string> version_cmd;
    if (const json::Value* c = tool->find("version_cmd")) {
        for (const json::Value& x : c->items) version_cmd.push_back(x.string);
    }
    std::string version_regex = tool->text("version_regex");
    std::string version_regex_replace = tool->text("version_regex_replace", "\\1");
    const std::string platform = current_platform();
    if (const json::Value* overrides = tool->find("platform_overrides")) {
        for (const json::Value& o : overrides->items) {
            const json::Value* platforms = o.find("platforms");
            bool match = false;
            if (platforms) {
                for (const json::Value& p : platforms->items) {
                    if (p.string == platform) match = true;
                }
            }
            if (!match) continue;
            if (const json::Value* c = o.find("version_cmd")) {
                version_cmd.clear();
                for (const json::Value& x : c->items) version_cmd.push_back(x.string);
            }
            if (o.find("version_regex")) version_regex = o.text("version_regex");
            if (o.find("version_regex_replace")) version_regex_replace = o.text("version_regex_replace");
        }
    }
    if (version_cmd.empty()) return 1;
    if (!exec_path.empty()) version_cmd[0] = exec_path;
    int status = 0;
    std::string out;
    if (!run_capture(version_cmd, status, out)) {
        std::cerr << "Failed to check tool support: (name: " << tool_name << ", exec: " << exec_path << ")\n";
        return 1;
    }
    if (status != 0) {
        std::cerr << "Failed to check tool support: (name: " << tool_name << ", exec: " << exec_path << ")\n";
        std::cerr << "non-zero exit code (" << status << ")\n";
        return 1;
    }
    std::string version = "unknown";
    if (out.find_first_not_of(" \t\r\n") == std::string::npos) {
        std::cerr << "tool " << tool_name << " ran but returned no version output.\n";
    } else {
        try {
            const std::regex re(version_regex);
            std::smatch m;
            if (std::regex_search(out, m, re)) {
                version = std::regex_replace(m.str(0), re, python_replacement(version_regex_replace));
            }
        } catch (const std::regex_error&) {
            std::cerr << "invalid version_regex for tool " << tool_name << "\n";
            return 1;
        }
    }
    bool supported = std::find(versions.begin(), versions.end(), version) != versions.end();
    std::cout << (supported ? "True" : "False") << "\n";
    return 0;
}

// err_codes_extract.py: error codes of the headers to CSV.
int err_codes_extract(const std::vector<std::string>& args) {
    std::vector<std::string> headers, context;
    std::string base_path, output;
    bool validate_codes = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        // argparse without append: a repeated option replaces the earlier values.
        auto list = [&](std::vector<std::string>& dst) {
            dst.clear();
            while (i + 1 < args.size() && args[i + 1].rfind("--", 0) != 0) dst.push_back(args[++i]);
        };
        if (a == "--headers") list(headers);
        else if (a == "--context-headers") list(context);
        else if (a == "--base-path" && i + 1 < args.size()) base_path = args[++i];
        else if (a == "--output" && i + 1 < args.size()) output = args[++i];
        else if (a == "--validate") validate_codes = true;
    }
    if (headers.empty()) {
        std::cerr << "No header files specified. Use --headers or --search-dirs.\n";
        return 1;
    }
    if (base_path.empty()) {
        const char* env = std::getenv("IDF_PATH");
        base_path = env ? env : fs::current_path().string();
    }
    std::string csv, err;
    if (!esp::errcodes::extract_csv(headers, context, base_path, validate_codes, csv, err)) {
        std::cerr << err << "\n";
        return 1;
    }
    if (validate_codes) std::cout << "Validation passed: no duplicate values or conflicting definitions.\n";
    return write_file(output, csv) ? 0 : 1;
}

// err_codes_to_c.py: the C source that registers the codes of a component.
int err_codes_to_c(const std::vector<std::string>& args) {
    std::string csv_path, output, component;
    std::vector<std::string> headers;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a == "--csv" && i + 1 < args.size()) csv_path = args[++i];
        else if (a == "--output" && i + 1 < args.size()) output = args[++i];
        else if (a == "--component" && i + 1 < args.size()) component = args[++i];
        else if (a == "--headers") {
            headers.clear();
            while (i + 1 < args.size() && args[i + 1].rfind("--", 0) != 0) headers.push_back(args[++i]);
        }
    }
    bool ok = false;
    const std::string csv = read_file(csv_path, ok);
    if (!ok) {
        std::cerr << "не открыт " << csv_path << "\n";
        return 1;
    }
    const std::time_t now = std::time(nullptr);
    const std::tm* local = std::localtime(&now);
    std::string source, err;
    if (!esp::errcodes::generate_c(csv, component, headers, local->tm_year + 1900, source, err)) {
        std::cerr << err << "\n";
        return 1;
    }
    return write_file(output, source) ? 0 : 1;
}

// efuse_table_gen.py: the eFuse table as a header and a source file in the working directory, for any chip.
int efuse_table_gen(const std::vector<std::string>& args) {
    std::string csv_path, target = "esp32";
    int max_blk_len = 256;
    bool quiet = false, debug = false, info = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a == "-t" || a == "--idf_target") target = i + 1 < args.size() ? args[++i] : target;
        else if (a == "-q" || a == "--quiet") quiet = true;
        else if (a == "--debug") debug = true;
        else if (a == "--info") info = true;
        else if (a == "--max_blk_len" && i + 1 < args.size()) max_blk_len = static_cast<int>(std::strtol(args[++i].c_str(), nullptr, 10));
        else if (a.rfind("-", 0) != 0) csv_path = a;
    }
    std::cout << "Max number of bits in BLK " << max_blk_len << "\n";
    if (info) {
        std::cerr << "efuse_table_gen: --info ещё не перенесён\n";
        return 2;
    }
    if (max_blk_len != 256 && max_blk_len != 192 && max_blk_len != 128) {
        std::cerr << "Unsupported block length = " << max_blk_len << "\n";
        return 2;
    }
    bool ok = false;
    const std::string csv = read_file(csv_path, ok);
    if (!ok) {
        std::cerr << "не открыт " << csv_path << "\n";
        return 2;
    }
    const std::string name = fs::path(csv_path).stem().string();
    if (!quiet) std::cerr << "Parsing efuse CSV input file " << csv_path << " ...\nVerifying efuse table...\n";
    const std::time_t now = std::time(nullptr);
    const int year = std::localtime(&now)->tm_year + 1900;
    esp::efuse::Output out;
    std::string err;
    if (!esp::efuse::build_table(csv, name, target, max_blk_len, debug, year, out, err)) {
        std::cerr << err << "\n";
        return 2;
    }
    const fs::path header = fs::path("include") / (name + ".h");
    const fs::path source = name + ".c";
    bool up_to_date = false;
    {
        bool exists = false;
        const std::string old = read_file(source.string(), exists);
        up_to_date = exists && old.find(out.md5) != std::string::npos;
    }
    if (up_to_date) {
        std::cout << "Source files do not require updating correspond to csv file.\n";
        return 0;
    }
    if (!quiet) std::cerr << "Creating efuse *.h file " << header.string() << " ...\nCreating efuse *.c file " << source.string() << " ...\n";
    fs::create_directories("include");
    if (!write_file(header.string(), out.header)) return 1;
    return write_file(source.string(), out.source) ? 0 : 1;
}

} // namespace

int dispatch_tool(const std::vector<std::string>& args);

int main(int argc, char** argv) {
    return dispatch_tool(std::vector<std::string>(argv + 1, argv + argc));
}

int dispatch_tool(const std::vector<std::string>& args) {
    if (args.size() >= 2 && args[0] == "-c") {
        if (args[1].find("importlib.metadata") != std::string::npos) {
            std::cout << "3.15.0\n";
            return 0;
        }
        return 2;
    }
    if (args.size() >= 2 && args[0] == "-m") {
        const std::vector<std::string> rest = normalize(std::vector<std::string>(args.begin() + 2, args.end()));
        if (args[1] == "kconfgen") return run_kconfgen(rest);
        if (args[1] == "esptool") {
            for (std::size_t i = 0; i < rest.size(); ++i) {
                if (rest[i] == "elf2image") {
                    return elf2image(std::vector<std::string>(rest.begin() + static_cast<std::ptrdiff_t>(i) + 1, rest.end()));
                }
            }
        }
        std::cerr << "idf-helper: модуль " << args[1] << " не поддерживается\n";
        return 2;
    }
    if (!args.empty() && fs::path(args[0]).filename() == "prepare_kconfig_files.py") {
        Env env;
        std::string sep = ";", env_file;
        for (std::size_t i = 1; i < args.size(); ++i) {
            if (args[i] == "--list-separator" && i + 1 < args.size()) sep = args[++i];
            else if (args[i] == "--env-file" && i + 1 < args.size()) env_file = args[++i];
        }
        bool ok = false;
        const std::string text = read_file(env_file, ok);
        if (!ok || !parse_env_json(text, env)) {
            std::cerr << "idf-helper: не прочитан env-файл " << env_file << "\n";
            return 2;
        }
        return prepare_kconfig_files(env, sep);
    }
    if (!args.empty() && fs::path(args[0]).filename() == "efuse_table_gen.py") {
        return efuse_table_gen(std::vector<std::string>(args.begin() + 1, args.end()));
    }
    if (!args.empty() && fs::path(args[0]).filename() == "err_codes_extract.py") {
        return err_codes_extract(std::vector<std::string>(args.begin() + 1, args.end()));
    }
    if (!args.empty() && fs::path(args[0]).filename() == "err_codes_to_c.py") {
        return err_codes_to_c(std::vector<std::string>(args.begin() + 1, args.end()));
    }
    if (!args.empty() && fs::path(args[0]).filename() == "idf_tools.py") {
        return idf_tools(args[0], std::vector<std::string>(args.begin() + 1, args.end()));
    }
    if (!args.empty() && fs::path(args[0]).filename() == "gen_gdbinit.py") {
        return gen_gdbinit(args[0], std::vector<std::string>(args.begin() + 1, args.end()));
    }
    if (!args.empty() && fs::path(args[0]).filename() == "parttool.py") {
        return parttool(std::vector<std::string>(args.begin() + 1, args.end()));
    }
    if (!args.empty() && fs::path(args[0]).filename() == "gen_esp32part.py") {
        return gen_esp32part(std::vector<std::string>(args.begin() + 1, args.end()));
    }
    if (!args.empty() && fs::path(args[0]).filename() == "ldgen.py") {
        return run_ldgen(normalize(std::vector<std::string>(args.begin() + 1, args.end())));
    }
    std::cerr << "idf-helper: команда не поддерживается\n";
    return 2;
}
