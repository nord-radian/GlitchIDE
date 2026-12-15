#include "target.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "json.hpp"

namespace fs = std::filesystem;

namespace target {

namespace {

std::uint64_t number_of(const json::Value* v) {
    if (!v) return 0;
    if (v->type == json::Value::Type::Number) return static_cast<std::uint64_t>(v->number);
    if (v->type == json::Value::Type::String) return std::strtoull(v->string.c_str(), nullptr, 0);
    return 0;
}

// Lower layers first: objects merge key by key, arrays are extended, other values are replaced.
void merge_layer(json::Value& dst, const json::Value& src) {
    if (dst.type == json::Value::Type::Object && src.type == json::Value::Type::Object) {
        for (std::size_t i = 0; i < src.keys.size(); ++i) {
            std::size_t j = 0;
            while (j < dst.keys.size() && dst.keys[j] != src.keys[i]) ++j;
            if (j < dst.keys.size()) {
                merge_layer(dst.items[j], src.items[i]);
            } else {
                dst.keys.push_back(src.keys[i]);
                dst.items.push_back(src.items[i]);
            }
        }
    } else if (dst.type == json::Value::Type::Array && src.type == json::Value::Type::Array) {
        dst.items.insert(dst.items.end(), src.items.begin(), src.items.end());
    } else {
        dst = src;
    }
}

bool read_json(const fs::path& file, json::Value& out, std::string& error) {
    std::ifstream in(file);
    if (!in) {
        error = "нет файла: " + file.u8string();
        return false;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    if (!json::parse(ss.str(), out, error)) {
        error = file.u8string() + ": " + error;
        return false;
    }
    return true;
}

// Schema 2: the target file names its chip (device) in "layers"; the device is read
// from devices/ next to it and merged under the target's own keys.
bool resolve_layers(const fs::path& targets_dir, const json::Value& root, json::Value& merged, std::string& error) {
    const json::Value* layers = root.find("layers");
    if (!layers || layers->type != json::Value::Type::Object) {
        error = "схема 2: нет блока layers";
        return false;
    }
    const std::string device = layers->text("device");
    if (device.empty()) {
        error = "схема 2: в layers не указано device";
        return false;
    }
    json::Value dev;
    if (!read_json(targets_dir / "devices" / (device + ".json"), dev, error)) return false;
    merged = dev;
    merge_layer(merged, root);
    return true;
}

} // namespace

bool load(const std::string& path, Target& out, std::string& error) {
    json::Value root;
    if (!read_json(fs::u8path(path), root, error)) return false;
    if (number_of(root.find("schema")) == 2) {
        json::Value merged;
        if (!resolve_layers(fs::u8path(path).parent_path(), root, merged, error)) {
            error = path + ": " + error;
            return false;
        }
        root = merged;
    }

    Target t;
    t.name = fs::u8path(path).stem().u8string();
    t.id = root.text("id");
    t.engine = root.text("engine");
    t.vendor = root.text("vendor");
    t.family = root.text("family");
    t.idcode = root.text("idcode");
    t.provenance = root.text("provenance");
    t.template_name = root.text("template");
    t.mcu = root.text("mcu");
    t.core = root.text("core");
    t.status = root.text("status");
    t.svd = root.text("svd");
    t.outputs = root.list("outputs");
    t.debug_probe = root.list("debug_probe");
    if (const json::Value* tc = root.find("toolchain")) {
        t.prefix = tc->text("prefix", "arm-none-eabi-");
        t.compiler_tool = tc->text("tool");
        t.std = tc->text("std", "gnu11");
        if (const json::Value* dl = tc->find("download")) {
            for (std::size_t i = 0; i < dl->keys.size(); ++i) {
                Download d;
                d.os = dl->keys[i];
                d.url = dl->items[i].text("url");
                d.extension = dl->items[i].text("archive");
                if (!d.url.empty()) t.downloads.push_back(d);
            }
        }
    }
    t.arch_flags = root.list("arch_flags");
    t.defines = root.list("defines");
    t.c_flags = root.list("c_flags");
    t.include_dirs = root.list("include_dirs");
    t.sources = root.list("sources");
    t.link_flags = root.list("link_flags");
    t.linker_script = root.text("linker_script");
    t.app_main = root.text("app_main");
    if (const json::Value* profiles = root.find("profiles")) {
        if (const json::Value* release = profiles->find("release")) {
            t.release_opt = release->text("opt", "-Os");
        }
    }
    if (const json::Value* memory = root.find("memory")) {
        // Region names are the linker's names (FLASH, MFLASH, RAM), taken from the keys.
        for (std::size_t i = 0; i < memory->keys.size(); ++i) {
            Region r;
            r.name = memory->keys[i];
            r.origin = number_of(memory->items[i].find("origin"));
            r.length = number_of(memory->items[i].find("length"));
            t.regions.push_back(r);
        }
    }
    t.core_irq_count = static_cast<int>(number_of(root.find("core_irq_count")));
    if (const json::Value* sdk = root.find("sdk")) {
        t.sdk.kind = sdk->text("kind");
        t.sdk.url = sdk->text("url");
        t.sdk.rev = sdk->text("rev");
        t.sdk.commit = sdk->text("commit");
        t.sdk.root = sdk->text("root");
        t.sdk.submodules = sdk->list("submodules");
        t.sdk.sha256 = sdk->text("sha256");
    }
    if (const json::Value* ocd = root.find("openocd")) {
        t.openocd.interface = ocd->text("interface");
        t.openocd.target = ocd->text("target");
        t.openocd.transport = ocd->text("transport");
        t.openocd.adapter_speed = static_cast<int>(number_of(ocd->find("adapter_speed")));
    }
    if (const json::Value* jl = root.find("jlink")) {
        t.jlink.device = jl->text("device");
        t.jlink.interface = jl->text("interface", "SWD");
        t.jlink.speed = static_cast<int>(number_of(jl->find("speed")));
    }
    if (const json::Value* fl = root.find("flash")) {
        t.flash.offset = number_of(fl->find("offset"));
        t.flash.algorithm = fl->text("algorithm");
        t.flash.size = number_of(fl->find("size"));
        t.flash.command = fl->text("command");
    }
    if (const json::Value* av = root.find("avrdude")) {
        t.avrdude.programmer = av->text("programmer");
        t.avrdude.part = av->text("part");
        t.avrdude.baud = static_cast<int>(number_of(av->find("baud")));
        t.avrdude.port = av->text("port");
    }
    if (const json::Value* es = root.find("esptool")) {
        t.esptool.baud = static_cast<int>(number_of(es->find("baud")));
        t.esptool.flash_mode = es->text("flash_mode");
        const std::uint64_t offset = number_of(es->find("offset"));
        if (offset != 0) t.esptool.offset = offset;
    }
    if (const json::Value* dfu = root.find("dfu")) {
        t.dfu.vid = dfu->text("vid");
        t.dfu.pid = dfu->text("pid");
        t.dfu.alt = static_cast<int>(number_of(dfu->find("alt")));
        t.dfu.offset = number_of(dfu->find("offset"));
    }
    if (const json::Value* pins = root.find("pins")) {
        if (pins->type == json::Value::Type::Array) {
            for (const json::Value& item : pins->items) {
                if (item.type != json::Value::Type::Object) continue;
                Pin p;
                p.name = item.text("name");
                p.port = item.text("port");
                p.index = static_cast<int>(number_of(item.find("index")));
                if (!item.find("index")) p.index = -1;
                p.functions = item.list("functions");
                p.adc_channel = static_cast<int>(number_of(item.find("adc_channel")));
                if (!item.find("adc_channel")) p.adc_channel = -1;
                if (const json::Value* io = item.find("input_only")) p.input_only = io->boolean;
                p.notes = item.text("notes");
                if (!p.name.empty()) t.pins.push_back(p);
            }
        }
    }

    t.idf_target = root.text("idf_target");
    t.ld_dir = root.text("ld_dir");
    t.rom_ld = root.list("rom_ld");
    t.soc_dir = root.text("soc_dir");
    t.efuse_target = root.text("efuse_target");
    t.idf_arch_flags = root.list("idf_arch_flags");

    if (t.id.empty()) error = path + ": не указан id";
    if (!error.empty()) return false;

    out = t;
    return true;
}

const Download* download_for_this_os(const Target& t) {
#ifdef _WIN32
    const char* os = "windows";
#else
    const char* os = "linux";
#endif
    for (const Download& d : t.downloads) {
        if (d.os == os) return &d;
    }
    return nullptr;
}

std::vector<std::string> list(const std::string& dir) {
    std::vector<std::string> names;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(fs::u8path(dir), ec)) {
        if (entry.path().extension() == ".json") names.push_back(entry.path().stem().u8string());
    }
    std::sort(names.begin(), names.end());
    return names;
}

std::vector<std::string> openocd_server_argv(const Target& t, int gdb_port, int telnet_port, int tcl_port) {
    if (t.openocd.interface.empty() || t.openocd.target.empty()) return {};
    std::vector<std::string> args{"openocd", "-f", t.openocd.interface, "-f", t.openocd.target};
    if (!t.openocd.transport.empty()) args.insert(args.end(), {"-c", "transport select " + t.openocd.transport});
    if (t.openocd.adapter_speed > 0) args.insert(args.end(), {"-c", "adapter speed " + std::to_string(t.openocd.adapter_speed)});
    args.insert(args.end(), {"-c", "gdb_port " + std::to_string(gdb_port),
                             "-c", "telnet_port " + std::to_string(telnet_port),
                             "-c", "tcl_port " + std::to_string(tcl_port)});
    return args;
}

std::vector<std::string> jlink_server_argv(const Target& t, int gdb_port) {
    if (t.jlink.device.empty()) return {};
    std::vector<std::string> args{"JLinkGDBServer", "-device", t.jlink.device,
                                  "-if", t.jlink.interface.empty() ? std::string("SWD") : t.jlink.interface};
    if (t.jlink.speed > 0) args.insert(args.end(), {"-speed", std::to_string(t.jlink.speed)});
    args.insert(args.end(), {"-port", std::to_string(gdb_port), "-noir", "-nogui"});
    return args;
}

bool server_ready_line(const std::string& line, int gdb_port) {
    return line.find("Listening on port " + std::to_string(gdb_port) + " for gdb connections") != std::string::npos ||
           line.find("Waiting for GDB connection") != std::string::npos;
}

bool server_failure_line(const std::string& line) {
    static const char* const markers[] = {"Error:", "Could not connect", "could not open", "open failed",
                                          "Connecting to J-Link failed"};
    for (const char* m : markers) {
        if (line.find(m) != std::string::npos) return true;
    }
    return false;
}

} // namespace target
