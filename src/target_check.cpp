#include "target_check.hpp"

#include <algorithm>
#include <filesystem>
#include <map>

#include "catalog.hpp"
#include "target.hpp"

namespace fs = std::filesystem;

namespace target {

namespace {

void add_error(std::vector<Finding>& out, const std::string& name, const std::string& text) {
    out.push_back(Finding{true, name, text});
}

void add_info(std::vector<Finding>& out, const std::string& name, const std::string& text) {
    out.push_back(Finding{false, name, text});
}

bool in_region(const Region& r, std::uint64_t address) {
    return address >= r.origin && address < r.origin + r.length;
}

} // namespace

std::vector<Finding> check_targets(const std::string& dir) {
    std::vector<Finding> out;
    std::vector<std::string> problems;
    const std::vector<IndexEntry> entries = scan(dir, problems);
    for (const std::string& p : problems) add_error(out, "", p);
    if (entries.empty() && problems.empty()) {
        add_error(out, "", "в " + dir + " нет описаний целей");
        return out;
    }

    std::vector<IndexEntry> indexed;
    std::string index_error;
    if (!read_index(dir, indexed, index_error)) {
        add_error(out, "", index_error);
    } else {
        std::map<std::string, std::string> have;
        for (const IndexEntry& e : indexed) have[e.path] = e.name;
        for (const IndexEntry& e : entries) {
            if (!have.count(e.path)) add_error(out, e.name, "нет в индексе, запустите glitch-ide --build-index");
        }
        for (const IndexEntry& e : indexed) {
            const bool present = std::any_of(entries.begin(), entries.end(),
                                             [&e](const IndexEntry& x) { return x.path == e.path; });
            if (!present) add_error(out, e.name, "в индексе есть, а файла нет: " + e.path);
        }
    }

    std::map<std::string, std::string> ids; // id -> the first file that uses it
    for (const IndexEntry& entry : entries) {
        const std::string& name = entry.name;
        Target t;
        std::string error;
        if (!load((fs::u8path(dir) / fs::u8path(entry.path)).u8string(), t, error)) {
            add_error(out, name, error);
            continue;
        }

        if (t.mcu.empty()) add_error(out, name, "не указан mcu: цель должна описывать один чип");
        if (t.core.empty()) add_error(out, name, "не указано ядро core");
        if (t.family.empty()) add_info(out, name, "не указано семейство family");
        if (t.provenance.empty()) add_info(out, name, "не указан источник данных provenance");

        const auto seen = ids.find(t.id);
        if (seen != ids.end()) {
            add_error(out, name, "id \"" + t.id + "\" уже используется в " + seen->second);
        } else {
            ids[t.id] = name;
        }

        for (std::size_t i = 0; i < t.regions.size(); ++i) {
            const Region& a = t.regions[i];
            if (a.length == 0) add_error(out, name, "регион " + a.name + " нулевой длины");
            for (std::size_t j = i + 1; j < t.regions.size(); ++j) {
                const Region& b = t.regions[j];
                if (a.length == 0 || b.length == 0) continue;
                if (a.origin < b.origin + b.length && b.origin < a.origin + a.length) {
                    add_error(out, name, "регионы " + a.name + " и " + b.name + " пересекаются");
                }
            }
        }

        if (t.flash.offset != 0 && t.engine.empty() && !t.regions.empty()) {
            const bool inside = std::any_of(t.regions.begin(), t.regions.end(),
                                            [&t](const Region& r) { return in_region(r, t.flash.offset); });
            if (!inside) add_error(out, name, "адрес прошивки не попадает ни в один регион памяти");
        }

        const bool wants_openocd = std::find(t.debug_probe.begin(), t.debug_probe.end(), "openocd") != t.debug_probe.end() ||
                                   std::find(t.debug_probe.begin(), t.debug_probe.end(), "stlink") != t.debug_probe.end();
        if (wants_openocd && (t.openocd.interface.empty() || t.openocd.target.empty())) {
            add_error(out, name, "программатор OpenOCD/ST-Link указан, но нет конфигов openocd");
        }
        const bool wants_jlink = std::find(t.debug_probe.begin(), t.debug_probe.end(), "jlink") != t.debug_probe.end();
        if (wants_jlink && t.jlink.device.empty()) {
            add_error(out, name, "программатор J-Link указан, но не задано устройство jlink.device");
        }

        if (!t.linker_script.empty()) {
            const fs::path local = fs::u8path(dir) / fs::u8path(entry.path).parent_path() / name / t.linker_script;
            std::error_code ec;
            if (!fs::is_regular_file(local, ec)) {
                add_info(out, name, "линкер-скрипт " + t.linker_script + " ищется в SDK при сборке");
            }
        }
    }
    return out;
}

} // namespace target
