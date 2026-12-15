#include "readiness.hpp"

#include <algorithm>

#include "flash.hpp"
#include "toolchain.hpp"
#include "tools.hpp"

namespace readiness {

namespace {

bool contains(const std::vector<std::string>& items, const std::string& value) {
    return std::find(items.begin(), items.end(), value) != items.end();
}

void add_backend(std::vector<std::string>& out, const std::string& backend) {
    if (backend.empty() || contains(out, backend)) return;
    out.push_back(backend);
}

std::string backend_for_probe(const std::string& probe) {
    if (probe == "stlink" || probe == "cmsis-dap" || probe == "openocd") return "openocd";
    if (probe == "jlink") return "jlink";
    if (probe == "dfu") return "dfu";
    return {};
}

} // namespace

std::vector<std::string> flash_backends(const target::Target& t) {
    std::vector<std::string> out;
    add_backend(out, flash::default_backend(t));
    for (const std::string& probe : t.debug_probe) add_backend(out, backend_for_probe(probe));
    // Config presence hints (keeps list useful even when debug_probe is sparse).
    if (!t.openocd.interface.empty() && !t.openocd.target.empty()) add_backend(out, "openocd");
    if (!t.jlink.device.empty()) add_backend(out, "jlink");
    if (!t.dfu.vid.empty() || !t.dfu.pid.empty()) add_backend(out, "dfu");
    if (!t.avrdude.programmer.empty() || t.prefix.rfind("avr-", 0) == 0) add_backend(out, "avrdude");
    if (t.engine == "esp-idf" || t.prefix.rfind("xtensa-", 0) == 0) {
        add_backend(out, "esp");
        add_backend(out, "esptool");
    }
    return out;
}

std::vector<BackendStatus> backend_statuses(const target::Target& t) {
    std::vector<BackendStatus> out;
    for (const std::string& backend : flash_backends(t)) {
        BackendStatus s;
        s.backend = backend;
        s.tool = flash::tool_name(backend);
        s.builtin = (backend == "esp");
        s.found = flash::available(backend);
        if (s.found && !s.builtin) {
            // Mirror flash::find_tool preference: manifest-installed tool first.
            const std::string manifest_name = (backend == "jlink") ? std::string("jlink") : s.tool;
            s.path = tools::find(manifest_name);
            if (s.path.empty() && backend == "esptool") s.path = tools::find("esptool");
        }
        out.push_back(std::move(s));
    }
    return out;
}

std::vector<std::string> build_blockers(bool sdk_required, bool sdk_ok, bool compiler_ok) {
    std::vector<std::string> out;
    if (sdk_required && !sdk_ok) out.push_back("нет SDK");
    if (!compiler_ok) out.push_back("нет компилятора");
    return out;
}

} // namespace readiness
