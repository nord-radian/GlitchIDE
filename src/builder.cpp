#include "builder.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "glob.hpp"
#include "sdk_sources.hpp"
#include "compile_db.hpp"
#include "toolchain.hpp"

namespace fs = std::filesystem;

namespace builder {

namespace {

std::string wrap(const std::string& s) {
    return "\"" + s + "\"";
}

std::vector<std::string> words(const std::string& s) {
    std::vector<std::string> out;
    std::istringstream in(s);
    std::string w;
    while (in >> w) out.push_back(w);
    return out;
}

std::string joined(const std::vector<std::string>& items) {
    std::string out;
    for (const std::string& item : items) {
        if (!out.empty()) out += ' ';
        out += item;
    }
    return out;
}

bool ends_with(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string tool_path(const std::string& dir, const std::string& prefix, const std::string& tool) {
    const std::string name = toolchain::tool_name(prefix, tool);
    if (dir.empty()) return name;
    return (fs::u8path(dir) / fs::u8path(name)).u8string();
}

// Everything a compile command needs besides the source and object paths.
struct CompileFlags {
    std::vector<std::string> common_argv;
    std::vector<std::string> common_shell;
    std::string std_name;
    std::string gcc;     // raw executable path
    std::string gxx;     // raw executable path
    std::string gcc_sh;  // shell-quoted for compile_commands.json / stamps
    std::string gxx_sh;
};

CompileFlags compile_flags(const Request& req, const std::vector<std::string>& includes) {
    const target::Target& t = req.target;
    const Options& o = req.options;
    CompileFlags f;
    // Target flags first, the settings after them, so the settings can override.
    std::vector<std::string> base = t.arch_flags;
    const std::vector<std::string> opt = words(o.opt.empty() ? t.release_opt : o.opt);
    base.insert(base.end(), opt.begin(), opt.end());
    if (o.debug) base.push_back("-g");
    base.insert(base.end(), t.c_flags.begin(), t.c_flags.end());
    if (o.extra_warnings) base.push_back("-Wextra");
    for (const std::string& flag : words(o.cflags)) base.push_back(flag);
    base.push_back("-Wall");
    base.push_back("-ffunction-sections");
    base.push_back("-fdata-sections");
    base.push_back("-MMD");
    base.push_back("-MP");
    f.common_argv = base;
    f.common_shell = base;
    for (const std::string& inc : includes) {
        f.common_argv.push_back("-I" + inc);
        f.common_shell.push_back("-I" + wrap(inc));
    }
    for (const std::string& def : t.defines) {
        f.common_argv.push_back("-D" + def);
        f.common_shell.push_back("-D" + def);
    }
    for (const std::string& def : words(o.defines)) {
        const std::string d = (def.rfind("-D", 0) == 0) ? def : ("-D" + def);
        f.common_argv.push_back(d);
        f.common_shell.push_back(d);
    }
    f.std_name = o.c_std.empty() ? t.std : o.c_std;
    f.gcc = tool_path(o.toolchain_dir, t.prefix, "gcc");
    f.gxx = tool_path(o.toolchain_dir, t.prefix, "g++");
    f.gcc_sh = toolchain::tool_command(o.toolchain_dir, t.prefix, "gcc");
    f.gxx_sh = toolchain::tool_command(o.toolchain_dir, t.prefix, "g++");
    return f;
}

// The compile commands of a planned build, the same words build() runs.
std::vector<compile_db::Unit> units_for(const Request& req, const Plan& p, const CompileFlags& f) {
    std::vector<compile_db::Unit> units;
    const fs::path obj_dir = fs::u8path(req.out_dir) / "obj";
    std::string directory = req.project_dir.empty() ? req.sdk_root : req.project_dir;
    std::error_code ec;
    const fs::path abs = fs::absolute(fs::u8path(directory), ec);
    if (!ec) directory = abs.u8string();
    for (const Source& src : p.sources) {
        const bool is_c = ends_with(src.path, ".c");
        const bool is_cxx = ends_with(src.path, ".cpp") || ends_with(src.path, ".cc") || ends_with(src.path, ".cxx");
        std::string command = (is_cxx ? f.gxx_sh : f.gcc_sh) + " -c " + wrap(src.path) + " -o "
            + wrap((obj_dir / fs::u8path(src.object)).u8string()) + " " + joined(f.common_shell);
        if (is_c) command += " -std=" + f.std_name;
        units.push_back({command, directory, src.path});
    }
    return units;
}

// Header files the object depends on, from the make-style file written with -MMD -MP.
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

// True when the object was built from this exact command and nothing it depends on changed.
bool up_to_date(const fs::path& obj, const fs::path& stamp, const std::string& command,
                const fs::path& dep_file, const fs::path& source) {
    std::error_code ec;
    if (!fs::exists(obj, ec) || !fs::exists(stamp, ec)) return false;
    std::ifstream in(stamp);
    std::stringstream ss;
    ss << in.rdbuf();
    if (ss.str() != command) return false;
    const auto obj_time = fs::last_write_time(obj, ec);
    if (ec || fs::last_write_time(source, ec) > obj_time) return false;
    if (!fs::exists(dep_file, ec)) return false;
    for (const fs::path& dep : dependencies(dep_file)) {
        if (!fs::exists(dep, ec) || fs::last_write_time(dep, ec) > obj_time) return false;
    }
    return true;
}

// Subfolders of <project>/lib: one library each, sorted.
std::vector<std::string> library_dirs(const fs::path& project) {
    std::vector<std::string> out;
    std::error_code ec;
    fs::directory_iterator it(project / "lib", ec);
    const fs::directory_iterator end;
    for (; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().u8string();
        std::error_code entry_ec;
        if (name.empty() || name[0] == '.' || !it->is_directory(entry_ec)) continue;
        out.push_back(name);
    }
    std::sort(out.begin(), out.end());
    return out;
}

// Address of a defined symbol from `nm` output: "08000198 W Reset_Handler".
bool symbol_address(const std::string& nm_text, const std::string& name, std::uint64_t& addr) {
    std::istringstream in(nm_text);
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream words_in(line);
        std::string value, type, sym;
        if (!(words_in >> value >> type >> sym) || sym != name) continue;
        addr = std::strtoull(value.c_str(), nullptr, 16);
        return true;
    }
    return false;
}

std::string hex(std::uint64_t v) {
    std::ostringstream s;
    s << "0x" << std::hex << v;
    return s.str();
}

std::uint32_t word_at(const std::vector<std::uint8_t>& bytes, std::size_t offset) {
    return static_cast<std::uint32_t>(bytes[offset]) | static_cast<std::uint32_t>(bytes[offset + 1]) << 8
        | static_cast<std::uint32_t>(bytes[offset + 2]) << 16 | static_cast<std::uint32_t>(bytes[offset + 3]) << 24;
}

// Stack top symbols: _estack is the usual name; the vendor linker scripts of K1921VK035 and K1986VE92 use __stack.
const char* const stack_symbols[] = {"_estack", "__stack", "__StackTop"};

// Checks the linked ARM image, the program is `nm` output of the ELF and the flashed image (the vector table).
std::string verify_image(const target::Target& t, const Options& o, const std::string& elf, const std::string& bin,
                         const job::Log& log) {
    if (!toolchain::available(o.toolchain_dir, t.prefix)) {
        log("проверка образа пропущена: нет тулчейна " + t.prefix + "gcc");
        return "";
    }
    std::string nm_text;
    const std::string nm = tool_path(o.toolchain_dir, t.prefix, "nm");
    const job::Log collect = [&nm_text](const std::string& line) { nm_text += line + "\n"; };
    if (job::run_argv({nm, elf}, collect) != 0) {
        log("проверка образа пропущена: " + nm + " не прочитал ELF");
        return "";
    }
    std::vector<std::uint8_t> head(8);
    std::ifstream in(fs::u8path(bin), std::ios::binary);
    in.read(reinterpret_cast<char*>(head.data()), static_cast<std::streamsize>(head.size()));
    head.resize(static_cast<std::size_t>(in.gcount()));
    const target::Region* flash = nullptr;
    for (const target::Region& r : t.regions) {
        if (r.name == "FLASH") flash = &r;
    }
    return check_vectors(nm_text, head, flash);
}

} // namespace

Plan plan(const Request& req) {
    Plan p;
    const target::Target& t = req.target;
    const fs::path sdk = fs::u8path(req.sdk_root);
    const bool in_project = !req.project_dir.empty();
    const fs::path project = fs::u8path(req.project_dir);
    const fs::path copies = project / "sdk";
    const bool local = in_project && sdk == copies / fs::u8path(t.name);
    const auto prefix = local ? "sdk/" + t.name + "/" : std::string("sdk/");
    std::error_code ec;

    if (!req.sdk_root.empty() && req.project_linker.empty()) {
        for (const auto& rel : sdk_files::sources(t, req.sdk_root, in_project)) {
            const fs::path copy = copies / fs::u8path(rel);
            const fs::path file = !local && fs::exists(copy, ec) ? copy : sdk / fs::u8path(rel);
            p.sources.push_back({file.u8string(), prefix + rel, "sdk/" + rel + ".o"});
        }
    }

    if (!req.sdk_root.empty()) {
        if (!local && in_project && fs::is_directory(copies, ec)) p.includes.push_back(copies.u8string());
        for (const std::string& dir : t.include_dirs) {
            const fs::path copy = copies / fs::u8path(dir);
            if (!local && in_project && fs::is_directory(copy, ec)) p.includes.push_back(copy.u8string());
            p.includes.push_back((sdk / fs::u8path(dir)).u8string());
        }
    }

    if (in_project) {
        const fs::path src_dir = project / "src";
        if (!fs::exists(src_dir / "main.c", ec)) {
            p.error = "в проекте нет src/main.c";
            return p;
        }
        for (const char* pattern : {"**/*.c", "**/*.cpp", "**/*.cc", "**/*.cxx", "**/*.S", "**/*.s"}) {
            for (const std::string& rel : glob::expand(src_dir.u8string(), pattern)) {
                p.sources.push_back({(src_dir / fs::u8path(rel)).u8string(), "src/" + rel, "proj/" + rel + ".o"});
            }
        }
        std::vector<std::string> own = {src_dir.u8string()};
        if (fs::is_directory(project / "include", ec)) own.push_back((project / "include").u8string());
        for (const std::string& lib : library_dirs(project)) {
            const fs::path lib_dir = project / "lib" / fs::u8path(lib);
            own.push_back(lib_dir.u8string());
            for (const char* pattern : {"**/*.c", "**/*.cpp", "**/*.cc", "**/*.cxx", "**/*.S", "**/*.s"}) {
                for (const std::string& rel : glob::expand(lib_dir.u8string(), pattern)) {
                    p.sources.push_back({(lib_dir / fs::u8path(rel)).u8string(), "lib/" + lib + "/" + rel,
                                         "lib/" + lib + "/" + rel + ".o"});
                }
            }
        }
        p.includes.insert(p.includes.begin(), own.begin(), own.end());
    }
    if (p.sources.empty()) p.error = "нет исходных файлов для сборки";
    return p;
}

std::string check_vectors(const std::string& nm_text, const std::vector<std::uint8_t>& vectors,
                          const target::Region* flash) {
    std::uint64_t reset = 0;
    if (!symbol_address(nm_text, "Reset_Handler", reset)) {
        return "нет Reset_Handler: нужен стартап (startup-файл) из SDK или шаблона";
    }
    std::uint64_t stack_top = 0;
    const char* stack_name = nullptr;
    for (const char* name : stack_symbols) {
        if (symbol_address(nm_text, name, stack_top)) {
            stack_name = name;
            break;
        }
    }
    if (!stack_name) {
        return "нет символа вершины стека (_estack) в линкер-скрипте";
    }
    if (vectors.size() < 8) {
        return "образ короче таблицы векторов (8 байт)";
    }
    const std::uint32_t sp = word_at(vectors, 0);
    const std::uint32_t handler = word_at(vectors, 4);
    if (static_cast<std::uint64_t>(sp) != stack_top) {
        return "таблица векторов не начинается с " + std::string(stack_name) + ": первое слово " + hex(sp)
            + ", ожидалось " + hex(stack_top);
    }
    if (static_cast<std::uint64_t>(handler & ~1u) != reset) {
        return "второе слово таблицы векторов " + hex(handler) + " не совпадает с адресом Reset_Handler "
            + hex(reset);
    }
    if (flash && (reset < flash->origin || reset >= flash->origin + flash->length)) {
        return "Reset_Handler " + hex(reset) + " вне FLASH (" + hex(flash->origin) + " - "
            + hex(flash->origin + flash->length) + ")";
    }
    return "";
}

static bool is_sdcc(const target::Target& t) {
    return t.core == "mcs51" || t.prefix == "sdcc" || t.compiler_tool == "sdcc";
}

static std::string sdcc_tool(const Options& o) {
    if (!o.toolchain_dir.empty()) {
        const fs::path p = fs::u8path(o.toolchain_dir) / "sdcc";
        if (fs::exists(p)) return p.u8string();
    }
    return "sdcc";
}

static int build_sdcc(const Request& req, const job::Log& log, Result& out) {
    const target::Target& t = req.target;
    const Options& o = req.options;
    const fs::path out_dir = fs::u8path(req.out_dir);
    const fs::path obj_dir = out_dir / "obj";
    std::error_code ec;
    fs::create_directories(obj_dir, ec);
    const Plan planned = plan(req);
    if (!planned.error.empty()) { log(planned.error); return 1; }
    const std::string sdcc = sdcc_tool(o);
    std::vector<std::string> base = {sdcc};
    base.insert(base.end(), t.arch_flags.begin(), t.arch_flags.end());
    if (!o.opt.empty()) {
        // SDCC doesn't use -O0/-Og the same way; keep simple
        if (o.opt.find("-Os") != std::string::npos || o.opt.find("-O2") != std::string::npos) {}
    }
    if (o.debug) base.push_back("--debug");
    for (const std::string& def : t.defines) { base.push_back("-D" + def); }
    for (const std::string& inc : planned.includes) { base.push_back("-I" + inc); }
    base.push_back("--std-" + (t.std.empty() ? std::string("c11") : t.std));
    std::vector<std::string> rels;
    for (const Source& src : planned.sources) {
        if (!(ends_with(src.path, ".c"))) { log("SDCC: пропущен неподдерживаемый файл " + src.label); continue; }
        const fs::path obj = obj_dir / fs::u8path(src.object);
        fs::path rel = obj; rel.replace_extension(".rel");
        fs::create_directories(obj.parent_path(), ec);
        std::vector<std::string> argv = base;
        argv.push_back("-c");
        argv.push_back(src.path);
        argv.push_back("-o");
        argv.push_back(rel.u8string());
        log("CC " + src.label);
        if (job::run_argv(argv, log) != 0) { log("сборка остановлена на " + src.label); return 1; }
        rels.push_back(rel.u8string());
    }
    if (rels.empty()) { log("нет исходников для SDCC"); return 1; }
    const fs::path ihx = out_dir / (t.id + ".ihx");
    std::vector<std::string> link = {sdcc};
    link.insert(link.end(), t.arch_flags.begin(), t.arch_flags.end());
    if (o.debug) link.push_back("--debug");
    link.push_back("-o");
    link.push_back(ihx.u8string());
    for (const std::string& r : rels) link.push_back(r);
    log("LINK " + ihx.filename().u8string());
    if (job::run_argv(link, log) != 0) { log("ошибка линковки"); return 1; }
    // hex
    const fs::path hex = out_dir / (t.id + ".hex");
    {
        const std::string packihx = o.toolchain_dir.empty() ? "packihx" : (fs::u8path(o.toolchain_dir) / "packihx").u8string();
        std::string cmd = packihx + " " + ihx.u8string() + " > " + hex.u8string();
        if (job::run_command(cmd, log) != 0) {
            std::error_code e; fs::copy_file(ihx, hex, fs::copy_options::overwrite_existing, e);
        }
    }
    // bin via makebin if available
    const fs::path bin = out_dir / (t.id + ".bin");
    const std::string makebin = o.toolchain_dir.empty() ? "makebin" : (fs::u8path(o.toolchain_dir) / "makebin").u8string();
    job::run_argv({makebin, "-p", ihx.u8string(), bin.u8string()}, log);
    out.elf = ihx.u8string();
    out.hex = hex.u8string();
    out.bin = bin.u8string();
    log("готово: " + hex.u8string());
    return 0;
}

std::vector<compile_db::Unit> compile_units(const Request& req, std::string& error) {
    const Plan planned = plan(req);
    if (!planned.error.empty()) {
        error = planned.error;
        return {};
    }
    if (is_sdcc(req.target)) { error.clear(); return {}; }
    error.clear();
    return units_for(req, planned, compile_flags(req, planned.includes));
}

int build(const Request& req, const job::Log& log, Result& out) {
    if (is_sdcc(req.target)) return build_sdcc(req, log, out);
    const target::Target& t = req.target;
    const Options& o = req.options;
    const fs::path sdk = fs::u8path(req.sdk_root);
    const fs::path out_dir = fs::u8path(req.out_dir);
    const fs::path obj_dir = out_dir / "obj";
    std::error_code ec;
    fs::create_directories(obj_dir, ec);
    if (ec) {
        log("не создана папка сборки: " + out_dir.u8string());
        return 1;
    }

    // A failed build must not leave the previous firmware behind.
    for (const char* ext : {"elf", "hex", "bin"}) {
        fs::remove(out_dir / fs::u8path(t.id + "." + ext), ec);
    }
    out.map = (out_dir / fs::u8path(t.id + ".map")).u8string();

    const Plan planned = plan(req);
    if (!planned.error.empty()) {
        log(planned.error);
        return 1;
    }
    const std::vector<Source>& sources = planned.sources;
    const std::vector<std::string>& includes = planned.includes;

    std::string ld_path;
    if (!req.project_linker.empty()) {
        ld_path = (fs::u8path(req.project_dir) / fs::u8path(req.project_linker)).u8string();
        if (!fs::exists(fs::u8path(ld_path), ec)) {
            log("нет линкер-скрипта проекта: " + ld_path);
            return 1;
        }
    } else if (!t.linker_script.empty()) {
        const std::string ls = t.linker_script;
        if (!ls.empty() && ls[0] == '/') {
            ld_path = ls;
        } else if (!req.sdk_root.empty() && fs::exists(sdk / fs::u8path(ls), ec)) {
            ld_path = (sdk / fs::u8path(ls)).u8string();
        } else if (!req.target_dir.empty() && fs::exists(fs::u8path(req.target_dir) / fs::u8path(ls), ec)) {
            ld_path = (fs::u8path(req.target_dir) / fs::u8path(ls)).u8string();
        } else if (!req.sdk_root.empty()) {
            ld_path = (sdk / fs::u8path(ls)).u8string();
        } else {
            ld_path = ls;
        }
        if (!fs::exists(fs::u8path(ld_path), ec)) {
            if (fs::exists(fs::u8path(ls), ec)) ld_path = ls;
            else {
                log("нет линкер-скрипта: " + ld_path);
                return 1;
            }
        }
    }

    // Target flags first, the settings after them, so the settings can override.
    const CompileFlags flags = compile_flags(req, includes);
    {
        std::string db_error;
        if (!compile_db::write_file((out_dir / "compile_commands.json").u8string(), units_for(req, planned, flags),
                                    db_error)) {
            log("compile_commands.json: " + db_error);
        }
    }
    bool has_cxx = false;
    std::vector<std::string> objects;
    for (const Source& src : sources) {
        const bool is_c = ends_with(src.path, ".c");
        const bool is_cxx = ends_with(src.path, ".cpp") || ends_with(src.path, ".cc") || ends_with(src.path, ".cxx");
        if (is_cxx) has_cxx = true;
        const fs::path obj = obj_dir / fs::u8path(src.object);
        const fs::path dep = obj_dir / fs::u8path(src.object + ".d");
        const fs::path stamp = obj_dir / fs::u8path(src.object + ".cmd");
        std::error_code mk;
        fs::create_directories(obj.parent_path(), mk);
        const std::string& comp = is_cxx ? flags.gxx : flags.gcc;
        const std::string& comp_sh = is_cxx ? flags.gxx_sh : flags.gcc_sh;
        std::string command = comp_sh + " -c " + wrap(src.path) + " -o " + wrap(obj.u8string())
            + " -MF " + wrap(dep.u8string()) + " " + joined(flags.common_shell);
        std::vector<std::string> argv = {comp, "-c", src.path, "-o", obj.u8string(), "-MF", dep.u8string()};
        argv.insert(argv.end(), flags.common_argv.begin(), flags.common_argv.end());
        if (is_c) {
            command += " -std=" + flags.std_name;
            argv.push_back("-std=" + flags.std_name);
        }
        objects.push_back(obj.u8string());

        if (up_to_date(obj, stamp, command, dep, fs::u8path(src.path))) continue;
        log("CC " + src.label);
        if (job::run_argv(argv, log) != 0) {
            log("сборка остановлена на " + src.label);
            return 1;
        }
        std::ofstream(stamp) << command;
    }

    const std::string elf = (out_dir / fs::u8path(t.id + ".elf")).u8string();
    const std::string hex = (out_dir / fs::u8path(t.id + ".hex")).u8string();
    const std::string bin = (out_dir / fs::u8path(t.id + ".bin")).u8string();

    log("LD " + t.id + ".elf");
    std::vector<std::string> link_args = t.arch_flags;
    if (!ld_path.empty()) {
        link_args.push_back("-L");
        link_args.push_back(fs::u8path(ld_path).parent_path().u8string());
        link_args.push_back("-T");
        link_args.push_back(ld_path);
    }
    link_args.push_back("-Wl,--gc-sections");
    link_args.push_back("-Wl,-Map=" + out.map);
    link_args.push_back("-Wl,--print-memory-usage");
    for (const std::string& f : t.link_flags) link_args.push_back(f);
    for (const std::string& f : words(o.ldflags)) link_args.push_back(f);
    const std::string linker = has_cxx ? flags.gxx : flags.gcc;
    std::vector<std::string> link_argv = {linker};
    link_argv.insert(link_argv.end(), link_args.begin(), link_args.end());
    link_argv.push_back("-o");
    link_argv.push_back(elf);
    link_argv.insert(link_argv.end(), objects.begin(), objects.end());
    if (job::run_argv(link_argv, log) != 0) {
        log("сборка не удалась на этапе компоновки");
        return 1;
    }

    const std::string objcopy = tool_path(o.toolchain_dir, t.prefix, "objcopy");
    if (job::run_argv({objcopy, "-O", "ihex", elf, hex}, log) != 0
        || job::run_argv({objcopy, "-O", "binary", elf, bin}, log) != 0) {
        log("не созданы HEX или BIN");
        return 1;
    }
    if (t.prefix.rfind("arm-", 0) == 0) {
        const std::string error = verify_image(t, o, elf, bin, log);
        if (!error.empty()) {
            log("ошибка образа: " + error);
            for (const char* ext : {"elf", "hex", "bin"}) {
                fs::remove(out_dir / fs::u8path(t.id + "." + ext), ec);
            }
            return 1;
        }
    }
    job::run_argv({tool_path(o.toolchain_dir, t.prefix, "size"), elf}, log);

    out.elf = elf;
    out.hex = hex;
    out.bin = bin;
    return 0;
}

} // namespace builder
