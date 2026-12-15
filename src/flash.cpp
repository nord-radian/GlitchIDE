#include "flash.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>

#include "esp_loader.hpp"
#include "probe.hpp"
#include "tools.hpp"

#ifdef _WIN32
#define PATH_LIST_SEP ';'
#else
#define PATH_LIST_SEP ':'
#endif

namespace fs = std::filesystem;

namespace flash {

namespace {

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool is_safe_shell_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == '.' ||
           c == '/' || c == '+' || c == ':' || c == '=' || c == '@' || c == ',';
}

// One argument for the shell.
std::string quote(const std::string& s) {
#ifdef _WIN32
    std::string out = "\"";
    for (char c : s) {
        if (c == '"') out += "\\\"";
        else out += c;
    }
    out += "\"";
    return out;
#else
    if (!s.empty() && std::all_of(s.begin(), s.end(), is_safe_shell_char)) return s;
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') out += "'\\''";
        else out += c;
    }
    out += "'";
    return out;
#endif
}

std::string join(const std::vector<std::string>& parts) {
    std::string out;
    for (const std::string& p : parts) {
        if (!out.empty()) out += ' ';
        out += quote(p);
    }
    return out;
}

std::string find_tool(const std::string& name) {
    if (name.find('/') != std::string::npos || name.find('\\') != std::string::npos) {
        std::error_code ec;
        return fs::is_regular_file(fs::u8path(name), ec) ? name : std::string();
    }
    const std::string own = tools::find(name);
    if (!own.empty()) return own;
    const char* env = std::getenv("PATH");
    if (!env) return {};
    std::istringstream dirs(env);
    std::string dir;
    while (std::getline(dirs, dir, PATH_LIST_SEP)) {
        if (dir.empty()) continue;
        const fs::path candidate = fs::u8path(dir) / name;
        std::error_code ec;
        if (fs::is_regular_file(candidate, ec)) return candidate.u8string();
#ifdef _WIN32
        const fs::path exe = candidate.string() + ".exe";
        if (fs::is_regular_file(exe, ec)) return exe.u8string();
#endif
    }
    return {};
}

// The image file in the format a backend prefers, with the avrdude format letter.
std::string image_for(const Image& img, bool prefer_elf) {
    if (prefer_elf && !img.elf.empty()) return img.elf;
    if (!img.hex.empty()) return img.hex;
    if (!img.elf.empty()) return img.elf;
    return img.bin;
}

// The avrdude part comes from the target (avrdude.part); empty when the target does not give one.
std::string avr_part(const target::Target& t) {
    return t.avrdude.part;
}

std::string esp_chip(const target::Target& t) {
    std::string chip;
    for (char c : lower(t.mcu)) {
        if (std::isalnum(static_cast<unsigned char>(c))) chip += c;
    }
    return chip.empty() ? "esp32" : chip;
}

int baud_or(const int requested, const int from_target, const int fallback) {
    if (requested > 0) return requested;
    if (from_target > 0) return from_target;
    return fallback;
}

std::string hex_value(const std::uint64_t v) {
    std::ostringstream out;
    out << "0x" << std::hex << v;
    return out.str();
}

bool ends_with(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool is_bin(const std::string& file) { return ends_with(file, ".bin"); }

bool is_hex_value(const std::string& s) {
    return s.size() > 2 && s.compare(0, 2, "0x") == 0 &&
           std::all_of(s.begin() + 2, s.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; });
}

// avrdude format letter for a file: i Intel HEX, e ELF, r raw binary.
char avr_format(const std::string& file) {
    if (ends_with(file, ".hex")) return 'i';
    if (ends_with(file, ".elf")) return 'e';
    return 'r';
}

// The OpenOCD command line up to the -c steps: configs, transport, speed and probe serial.
std::vector<std::string> openocd_base(const Request& req) {
    const target::Target& t = req.target;
    std::vector<std::string> args{"openocd",
                                  "-f", t.openocd.interface,
                                  "-f", t.openocd.target};
    if (!t.openocd.transport.empty()) {
        args.push_back("-c");
        args.push_back("transport select " + t.openocd.transport);
    }
    if (t.openocd.adapter_speed > 0) {
        args.push_back("-c");
        args.push_back("adapter speed " + std::to_string(t.openocd.adapter_speed));
    }
    if (!req.probe_serial.empty()) {
        args.push_back("-c");
        args.push_back("adapter serial " + req.probe_serial);
    }
    return args;
}

// An OpenOCD run: each step is one -c command, then shutdown.
std::vector<std::string> openocd_session_argv(const Request& req, const std::vector<std::string>& steps) {
    std::vector<std::string> args = openocd_base(req);
    for (const std::string& step : steps) {
        args.push_back("-c");
        args.push_back(step);
    }
    args.push_back("-c");
    args.push_back("shutdown");
    return args;
}

std::vector<std::string> openocd_command_argv(const Request& req) {
    const target::Target& t = req.target;
    if (t.openocd.interface.empty() || t.openocd.target.empty()) return {};
    const std::string file = image_for(req.image, true);
    if (file.empty()) return {};
    std::vector<std::string> args = openocd_base(req);
    std::string program = "program {" + file + "}";
    if (req.verify) program += " verify";
    if (req.reset) program += " reset";
    program += " exit";
    args.push_back("-c");
    args.push_back(program);
    return args;
}

// avrdude programmer, part, port and baud: the start of every avrdude command.
std::vector<std::string> avr_base(const Request& req) {
    const target::Target& t = req.target;
    const std::string programmer = t.avrdude.programmer.empty() ? "arduino" : t.avrdude.programmer;
    // USB programmers (usbasp, usbtiny) are addressed as "-P usb", not by a serial port.
    const bool usb_programmer = programmer == "usbasp" || programmer == "usbtiny";
    const std::string port = usb_programmer ? std::string("usb") : (!req.port.empty() ? req.port : t.avrdude.port);
    const int baud = baud_or(req.baud, t.avrdude.baud, 115200);
    std::vector<std::string> args{"avrdude", "-c", programmer, "-p", avr_part(t)};
    if (!port.empty()) {
        args.push_back("-P");
        args.push_back(port);
    }
    if (baud > 0) {
        args.push_back("-b");
        args.push_back(std::to_string(baud));
    }
    return args;
}

bool avr_ready(const Request& req) {
    const target::Target& t = req.target;
    return (!t.avrdude.programmer.empty() || t.prefix.rfind("avr-", 0) == 0) && !t.avrdude.part.empty();
}

std::vector<std::string> avrdude_command_argv(const Request& req) {
    if (!avr_ready(req)) return {};
    const std::string hex = !req.image.hex.empty() ? req.image.hex : req.image.elf;
    if (hex.empty()) return {};
    const char format = !req.image.hex.empty() ? 'i' : 'e';
    std::vector<std::string> args = avr_base(req);
    if (req.erase) args.push_back("-e");
    if (!req.verify) args.push_back("-V");
    args.push_back("-U");
    args.push_back(std::string("flash:w:") + hex + ":" + format);
    return args;
}

// esptool with the chip, port, baud and the after-reset option: the start of every esptool command.
std::vector<std::string> esp_base(const Request& req) {
    const target::Target& t = req.target;
    const std::string tool = req.tool.empty() ? "esptool" : req.tool;
    std::vector<std::string> args{tool, "--chip", esp_chip(t)};
    const std::string port = !req.port.empty() ? req.port : t.avrdude.port;
    if (!port.empty()) {
        args.push_back("--port");
        args.push_back(port);
    }
    const int baud = baud_or(req.baud, t.esptool.baud, 460800);
    args.push_back("--baud");
    args.push_back(std::to_string(baud));
    if (!req.reset) {
        args.push_back("--after");
        args.push_back("no-reset");
    }
    return args;
}

std::vector<std::string> esptool_command_argv(const Request& req) {
    const target::Target& t = req.target;
    std::vector<std::string> args = esp_base(req);
    args.push_back("write-flash");
    args.push_back("-z");
    const std::string mode = req.flash_mode.empty() ? t.esptool.flash_mode : req.flash_mode;
    if (!mode.empty()) {
        args.push_back("--flash-mode");
        args.push_back(mode);
    }
    if (!req.flash_freq.empty()) {
        args.push_back("--flash-freq");
        args.push_back(req.flash_freq);
    }
    if (!req.flash_size.empty()) {
        args.push_back("--flash-size");
        args.push_back(req.flash_size);
    }
    if (req.erase) args.push_back("--erase-all");
    if (!req.image.parts.empty()) {
        for (const auto& [address, file] : req.image.parts) {
            std::ostringstream hex;
            hex << "0x" << std::hex << address;
            args.push_back(hex.str());
            args.push_back(file);
        }
    } else if (!req.image.bin.empty()) {
        std::ostringstream address;
        address << "0x" << std::hex << t.esptool.offset;
        args.push_back(address.str());
        args.push_back(req.image.bin);
    } else {
        return {};
    }
    return args;
}

// dfu-util with the VID:PID and the alternate setting: the start of every DFU command.
std::vector<std::string> dfu_base(const Request& req) {
    const target::Target& t = req.target;
    std::vector<std::string> args{"dfu-util"};
    if (!t.dfu.vid.empty() && !t.dfu.pid.empty()) {
        args.push_back("-d");
        args.push_back(t.dfu.vid + ":" + t.dfu.pid);
    }
    args.push_back("-a");
    args.push_back(std::to_string(t.dfu.alt));
    return args;
}

std::vector<std::string> dfu_command_argv(const Request& req) {
    const target::Target& t = req.target;
    if (req.image.bin.empty()) return {};
    std::vector<std::string> args = dfu_base(req);
    args.push_back("-D");
    args.push_back(req.image.bin);
    if (t.dfu.offset != 0 || req.reset) {
        std::ostringstream target;
        target << "0x" << std::hex << t.dfu.offset;
        if (req.reset) target << ":leave";
        args.push_back("-s");
        args.push_back(target.str());
    }
    return args;
}

// JLinkExe with the device, interface, speed and probe serial: the start of every J-Link command.
std::vector<std::string> jlink_base(const Request& req) {
    const target::Target& t = req.target;
    std::vector<std::string> args{req.tool.empty() ? std::string("JLinkExe") : req.tool,
                                  "-device", t.jlink.device,
                                  "-if", t.jlink.interface.empty() ? "SWD" : t.jlink.interface};
    if (t.jlink.speed > 0) {
        args.push_back("-speed");
        args.push_back(std::to_string(t.jlink.speed));
    }
    if (!req.probe_serial.empty()) {
        args.push_back("-USB");
        args.push_back(req.probe_serial);
    }
    return args;
}

std::vector<std::string> jlink_command_argv(const Request& req) {
    if (req.target.jlink.device.empty()) return {};
    const std::string script = (req.out_dir.empty() ? std::string() : req.out_dir + "/") + "flash.jlink";
    std::vector<std::string> args = jlink_base(req);
    args.push_back("-CommanderScript");
    args.push_back(script);
    return args;
}

// A printable form of the built-in ESP32 loader invocation.
std::string esp_command(const Request& req) {
    std::ostringstream out;
    out << "esp-loader";
    const std::string port = !req.port.empty() ? req.port : req.target.avrdude.port;
    if (!port.empty()) out << " --port " << port;
    out << std::hex;
    if (!req.image.parts.empty()) {
        for (const auto& [address, file] : req.image.parts) out << " 0x" << address << " " << file;
    } else if (!req.image.bin.empty()) {
        out << " 0x" << req.target.esptool.offset << " " << req.image.bin;
    } else {
        return {};
    }
    return out.str();
}

std::vector<std::string> openocd_op_argv(const Request& req, Op op, const std::string& file) {
    const target::Target& t = req.target;
    if (t.openocd.interface.empty() || t.openocd.target.empty()) return {};
    const std::string at = hex_value(t.flash.offset);
    const std::string length = hex_value(t.flash.size);
    switch (op) {
    case Op::Read:
        if (file.empty() || t.flash.size == 0) return {};
        return openocd_session_argv(req, {"init", "reset halt", "dump_image " + file + " " + at + " " + length});
    case Op::Erase:
        if (t.flash.size == 0) return {};
        return openocd_session_argv(req, {"init", "reset halt", "flash erase_address " + at + " " + length});
    case Op::Identify:
        return openocd_session_argv(req, {"init", "scan_chain"});
    case Op::Verify:
        if (file.empty()) return {};
        return openocd_session_argv(req, {"init", "reset halt", "verify_image " + file + (is_bin(file) ? " " + at : std::string())});
    case Op::Halt:
        return openocd_session_argv(req, {"init", "halt"});
    case Op::Reset:
        return openocd_session_argv(req, {"init", "reset run"});
    case Op::Resume:
        return openocd_session_argv(req, {"init", "resume"});
    default:
        return {};
    }
}

std::vector<std::string> avrdude_op_argv(const Request& req, Op op, const std::string& file) {
    if (!avr_ready(req)) return {};
    std::vector<std::string> args = avr_base(req);
    switch (op) {
    case Op::Read:
        if (file.empty()) return {};
        args.push_back("-U");
        args.push_back("flash:r:" + file + ":" + std::string(1, avr_format(file)));
        break;
    case Op::Erase:
        args.push_back("-e");
        break;
    case Op::Identify:
        break;
    case Op::Verify:
        if (file.empty()) return {};
        args.push_back("-U");
        args.push_back("flash:v:" + file + ":" + std::string(1, avr_format(file)));
        break;
    default:
        return {};
    }
    return args;
}

std::vector<std::string> esptool_op_argv(const Request& req, Op op, const std::string& file) {
    const target::Target& t = req.target;
    std::vector<std::string> args = esp_base(req);
    switch (op) {
    case Op::Read:
        if (file.empty() || t.flash.size == 0) return {};
        args.insert(args.end(), {"read-flash", "0x0", hex_value(t.flash.size), file});
        break;
    case Op::Erase:
        args.push_back("erase-flash");
        break;
    case Op::Identify:
        args.push_back("chip-id");
        break;
    case Op::FlashId:
        args.push_back("flash-id");
        break;
    case Op::Verify:
        if (file.empty() || !is_bin(file)) return {};
        args.insert(args.end(), {"verify-flash", hex_value(t.esptool.offset), file});
        break;
    case Op::Reset:
        args.push_back("run");
        break;
    default:
        return {};
    }
    return args;
}

std::vector<std::string> dfu_op_argv(const Request& req, Op op, const std::string& file) {
    const target::Target& t = req.target;
    if (op == Op::Identify) return {"dfu-util", "-l"};
    if (op == Op::Detach) {
        if (t.dfu.vid.empty() || t.dfu.pid.empty()) return {};
        return {"dfu-util", "-d", t.dfu.vid + ":" + t.dfu.pid, "-e"};
    }
    std::vector<std::string> args = dfu_base(req);
    switch (op) {
    case Op::Read:
        if (file.empty() || t.flash.size == 0) return {};
        args.insert(args.end(), {"-s", hex_value(t.flash.offset) + ":" + hex_value(t.flash.size), "-U", file});
        break;
    case Op::Erase:
        args.insert(args.end(), {"-s", hex_value(t.flash.offset) + ":mass-erase:force"});
        break;
    default:
        return {};
    }
    return args;
}

std::string op_script_path(const Request& req) {
    return (req.out_dir.empty() ? std::string() : req.out_dir + "/") + "op.jlink";
}

// The J-Link commander steps of an operation, framed by connect and exit. Empty when the operation is not possible.
std::vector<std::string> jlink_op_lines(const Request& req, Op op, const std::string& file) {
    const target::Target& t = req.target;
    if (t.jlink.device.empty()) return {};
    const std::string at = hex_value(t.flash.offset);
    std::vector<std::string> body;
    switch (op) {
    case Op::Read:
        if (file.empty() || t.flash.size == 0) return {};
        body.push_back("SaveBin " + file + ", " + at + ", " + hex_value(t.flash.size));
        break;
    case Op::Erase:
        body.push_back("Erase");
        break;
    case Op::Identify:
        break;
    case Op::Verify:
        if (file.empty() || !is_bin(file)) return {};
        body.push_back("VerifyBin " + file + ", " + at);
        break;
    case Op::Halt:
        body.push_back("Halt");
        break;
    case Op::Reset:
        body.push_back("Reset");
        body.push_back("Go");
        break;
    case Op::Resume:
        body.push_back("Go");
        break;
    default:
        return {};
    }
    std::vector<std::string> lines;
    lines.push_back("SelectInterface " + (t.jlink.interface.empty() ? std::string("SWD") : t.jlink.interface));
    if (t.jlink.speed > 0) lines.push_back("Speed " + std::to_string(t.jlink.speed));
    lines.push_back("Connect");
    lines.insert(lines.end(), body.begin(), body.end());
    lines.push_back("Exit");
    return lines;
}

static std::string expand_flash_cmd(const Request& req, const std::string& tmpl) {
    std::string out = tmpl;
    auto replace_all = [&](const std::string& key, const std::string& val) {
        std::size_t pos = 0;
        while ((pos = out.find(key, pos)) != std::string::npos) {
            out.replace(pos, key.size(), val);
            pos += val.size();
        }
    };
    std::string image = req.image.hex.empty() ? (req.image.bin.empty() ? req.image.elf : req.image.bin) : req.image.hex;
    replace_all("$IMAGE", image);
    replace_all("$HEX", req.image.hex);
    replace_all("$BIN", req.image.bin);
    replace_all("$ELF", req.image.elf);
    return out;
}

static std::vector<std::string> custom_command_argv(const Request& req) {
    const std::string cmd = expand_flash_cmd(req, req.target.flash.command);
    if (cmd.empty()) return {};
#ifdef _WIN32
    return {"cmd", "/C", cmd};
#else
    return {"/bin/sh", "-lc", cmd};
#endif
}

std::vector<std::string> command_argv(const Request& req) {
    const std::string backend = req.backend.empty() ? default_backend(req.target) : req.backend;
    if (backend == "custom") return custom_command_argv(req);
    if (backend == "openocd") return openocd_command_argv(req);
    if (backend == "avrdude") return avrdude_command_argv(req);
    if (backend == "esptool") return esptool_command_argv(req);
    if (backend == "dfu") return dfu_command_argv(req);
    if (backend == "jlink") return jlink_command_argv(req);
    return {};
}

std::vector<std::string> op_command_argv(const Request& req, Op op, const std::string& file) {
    const std::string backend = req.backend.empty() ? default_backend(req.target) : req.backend;
    if (backend == "custom") {
        if (op != Op::FlashId && op != Op::Verify) return {}; // only flash-like op
        (void)file;
        return custom_command_argv(req);
    }
    if (backend == "openocd") return openocd_op_argv(req, op, file);
    if (backend == "avrdude") return avrdude_op_argv(req, op, file);
    if (backend == "esptool") return esptool_op_argv(req, op, file);
    if (backend == "dfu") return dfu_op_argv(req, op, file);
    if (backend == "jlink") {
        if (jlink_op_lines(req, op, file).empty()) return {};
        std::vector<std::string> args = jlink_base(req);
        args.push_back("-CommanderScript");
        args.push_back(op_script_path(req));
        return args;
    }
    return {};
}

std::vector<std::string> reset_command_argv(const Request& req, bool resume) {
    const std::string backend = req.backend.empty() ? default_backend(req.target) : req.backend;
    const target::Target& t = req.target;
    if (backend == "openocd") {
        if (t.openocd.interface.empty() || t.openocd.target.empty()) return {};
        return openocd_session_argv(req, {"init", resume ? "resume" : "reset run"});
    }
    if (backend == "jlink") return op_command_argv(req, resume ? Op::Resume : Op::Reset, {});
    if (backend == "esptool") {
        const std::string tool = req.tool.empty() ? "esptool" : req.tool;
        std::vector<std::string> args{tool, "--chip", esp_chip(t)};
        const std::string port = !req.port.empty() ? req.port : t.avrdude.port;
        if (!port.empty()) {
            args.push_back("--port");
            args.push_back(port);
        }
        args.push_back("run");
        return args;
    }
    return {};
}

} // namespace


std::string command(const Request& req) {
    const std::string backend = req.backend.empty() ? default_backend(req.target) : req.backend;
    if (backend == "esp") return esp_command(req);
    return join(command_argv(req));
}

std::string reset_command(const Request& req, bool resume) {
    return join(reset_command_argv(req, resume));
}

std::string op_command(const Request& req, Op op, const std::string& file) {
    return join(op_command_argv(req, op, file));
}


std::string avr_fuse_command(const Request& req, const std::string& memory, const std::string& value) {
    if (!avr_ready(req)) return {};
    if (memory != "lfuse" && memory != "hfuse" && memory != "efuse" && memory != "lock") return {};
    std::vector<std::string> args = avr_base(req);
    args.push_back("-U");
    if (value.empty()) {
        args.push_back(memory + ":r:-:h");
    } else {
        if (!is_hex_value(value)) return {};
        args.push_back(memory + ":w:" + value + ":m");
    }
    return join(args);
}

std::string stm32_option_write_command(const Request& req, bool hardware_watchdog,
                                       bool reset_standby, bool reset_stop, std::uint8_t user) {
    if (req.target.openocd.interface.empty() || req.target.openocd.target.empty()) return {};
    std::ostringstream hex;
    hex << "0x" << std::hex << std::setw(2) << std::setfill('0') << static_cast<int>(user);
    const std::string write = std::string("stm32f1x options_write 0 ") +
                              (hardware_watchdog ? "HWWDG" : "SWWDG") + " " +
                              (reset_standby ? "RSTSTNDBY" : "NORSTSTNDBY") + " " +
                              (reset_stop ? "RSTSTOP" : "NORSTSTOP") + " USEROPT " + hex.str();
    return join(openocd_session_argv(req, {"init", "reset halt", write, "reset run"}));
}

std::vector<std::pair<std::uint64_t, std::string>> parse_flash_args(
    const std::string& text, const std::string& dir,
    std::string* mode, std::string* freq, std::string* size) {
    std::vector<std::pair<std::uint64_t, std::string>> parts;
    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::istringstream words(line);
        std::vector<std::string> tokens;
        std::string token;
        while (words >> token) tokens.push_back(token);
        if (tokens.empty()) continue;
        if (tokens[0].rfind("0x", 0) == 0 && tokens.size() >= 2) {
            std::string file = tokens[1];
            if (file.rfind("/", 0) != 0 && !dir.empty()) file = dir + "/" + file;
            parts.emplace_back(std::strtoull(tokens[0].c_str(), nullptr, 0), file);
            continue;
        }
        for (std::size_t i = 0; i + 1 < tokens.size(); i += 2) {
            if (tokens[i] == "--flash-mode" && mode) *mode = tokens[i + 1];
            else if (tokens[i] == "--flash-freq" && freq) *freq = tokens[i + 1];
            else if (tokens[i] == "--flash-size" && size) *size = tokens[i + 1];
        }
    }
    return parts;
}

std::string default_backend(const target::Target& t) {
    if (!t.flash.command.empty()) return "custom";
    if (t.prefix.rfind("avr-", 0) == 0 || !t.avrdude.programmer.empty()) return "avrdude";
    if (t.engine == "esp-idf" || t.prefix.rfind("xtensa-", 0) == 0) return "esp";
    if (!t.dfu.vid.empty() || !t.dfu.pid.empty()) return "dfu";
    if (!t.openocd.interface.empty() && !t.openocd.target.empty()) return "openocd";
    if (!t.jlink.device.empty()) return "jlink";
    for (const std::string& p : t.debug_probe) {
        if (p == "jlink") return "jlink";
        if (p == "openocd" || p == "stlink" || p == "cmsis-dap") return "openocd";
        if (p == "dfu") return "dfu";
    }
    return "openocd";
}

std::string tool_name(const std::string& backend) {
    if (backend == "openocd") return "openocd";
    if (backend == "jlink") {
#ifdef _WIN32
        return "JLink.exe";
#else
        return "JLinkExe";
#endif
    }
    if (backend == "avrdude") return "avrdude";
    if (backend == "esptool") return "esptool";
    if (backend == "dfu") return "dfu-util";
    if (backend == "esp") return "встроенный загрузчик ESP32";
    if (backend == "custom") return "внешняя команда";
    return {};
}

bool available(const std::string& backend) {
    if (backend == "esp") return true;
    if (backend == "custom") return true; // availability depends on the configured command
    if (backend == "esptool") {
        return !find_tool("esptool").empty() || !find_tool("esptool.py").empty();
    }
    const std::string name = tool_name(backend);
    return !name.empty() && !find_tool(name).empty();
}

std::string jlink_script(const Request& req) {
    const target::Target& t = req.target;
    std::vector<std::string> lines;
    lines.push_back("SelectInterface " + (t.jlink.interface.empty() ? std::string("SWD") : t.jlink.interface));
    if (t.jlink.speed > 0) lines.push_back("Speed " + std::to_string(t.jlink.speed));
    lines.push_back("Connect");
    if (req.erase) lines.push_back("Erase");
    if (!req.image.hex.empty()) {
        lines.push_back("LoadFile " + req.image.hex);
    } else if (!req.image.elf.empty()) {
        lines.push_back("LoadFile " + req.image.elf);
    } else if (!req.image.bin.empty()) {
        lines.push_back("LoadFile " + req.image.bin + ", " + hex_value(t.flash.offset));
    }
    if (req.verify && !req.image.bin.empty()) {
        lines.push_back("VerifyBin " + req.image.bin + ", " + hex_value(t.flash.offset));
    }
    if (req.reset) {
        lines.push_back("Reset");
        lines.push_back("Go");
    }
    lines.push_back("Exit");
    std::string out;
    for (const std::string& line : lines) out += line + "\n";
    return out;
}



std::string op_script(const Request& req, Op op, const std::string& file) {
    const std::string backend = req.backend.empty() ? default_backend(req.target) : req.backend;
    if (backend != "jlink") return {};
    std::string out;
    for (const std::string& line : jlink_op_lines(req, op, file)) out += line + "\n";
    return out;
}


std::vector<ImagePart> image_parts(const std::vector<std::pair<std::uint64_t, std::string>>& parts) {
    std::vector<ImagePart> out;
    for (const auto& [address, file] : parts) {
        ImagePart p;
        p.address = address;
        p.file = file;
        const std::string base = fs::u8path(file).filename().u8string();
        const std::string l = lower(base);
        if (l.find("bootloader") != std::string::npos) p.name = "bootloader";
        else if (l.find("partition") != std::string::npos) p.name = "таблица разделов";
        else if (address >= 0x10000) p.name = "приложение";
        else p.name = base;
        std::error_code ec;
        const std::uintmax_t size = fs::file_size(fs::u8path(file), ec);
        if (!ec) p.size = size;
        out.push_back(std::move(p));
    }
    return out;
}

std::vector<Partition> parse_partition_table(const std::vector<std::uint8_t>& table) {
    std::vector<Partition> out;
    auto le32 = [](const std::uint8_t* p) {
        return static_cast<std::uint64_t>(p[0]) | (static_cast<std::uint64_t>(p[1]) << 8) |
               (static_cast<std::uint64_t>(p[2]) << 16) | (static_cast<std::uint64_t>(p[3]) << 24);
    };
    for (std::size_t at = 0; at + 32 <= table.size(); at += 32) {
        const std::uint8_t* e = table.data() + at;
        const std::uint16_t magic = static_cast<std::uint16_t>(e[0] | (e[1] << 8));
        if (magic == 0xEBEB) break; // MD5 record: the table ends here
        if (magic != 0x50AA) break; // empty entry (0xFFFF) or not a table
        Partition p;
        p.type = e[2];
        p.subtype = e[3];
        p.offset = le32(e + 4);
        p.size = le32(e + 8);
        std::size_t len = 0;
        while (len < 16 && e[12 + len] != 0) ++len;
        p.name.assign(reinterpret_cast<const char*>(e + 12), len);
        out.push_back(std::move(p));
    }
    return out;
}

std::string partition_kind(std::uint8_t type, std::uint8_t subtype) {
    if (type == 0) {
        if (subtype == 0) return "app/factory";
        if (subtype >= 0x10 && subtype <= 0x1F) return "app/ota_" + std::to_string(subtype - 0x10);
        if (subtype == 0x20) return "app/test";
        return "app/0x" + [&] {
            std::ostringstream out;
            out << std::hex << static_cast<int>(subtype);
            return out.str();
        }();
    }
    if (type == 1) {
        switch (subtype) {
        case 0x00: return "data/ota";
        case 0x01: return "data/phy";
        case 0x02: return "data/nvs";
        case 0x03: return "data/coredump";
        case 0x04: return "data/nvs_keys";
        case 0x05: return "data/efuse";
        case 0x06: return "data/undefined";
        case 0x80: return "data/esphttpd";
        case 0x81: return "data/fat";
        case 0x82: return "data/spiffs";
        case 0x83: return "data/littlefs";
        default: break;
        }
    }
    std::ostringstream out;
    out << "тип 0x" << std::hex << static_cast<int>(type) << " подтип 0x" << static_cast<int>(subtype);
    return out.str();
}

std::string size_text(std::uint64_t bytes) {
    std::ostringstream out;
    if (bytes < 1024) {
        out << bytes << " Б";
    } else if (bytes < 1024ull * 1024) {
        out << std::fixed << std::setprecision(bytes % 1024 == 0 ? 0 : 1)
            << static_cast<double>(bytes) / 1024.0 << " КБ";
    } else {
        out << std::fixed << std::setprecision(bytes % (1024ull * 1024) == 0 ? 0 : 1)
            << static_cast<double>(bytes) / (1024.0 * 1024.0) << " МБ";
    }
    return out.str();
}

const std::vector<std::string>& avr_fuse_memories() {
    static const std::vector<std::string> memories{"lfuse", "hfuse", "efuse", "lock"};
    return memories;
}

std::string avr_fuse_title(const std::string& memory) {
    if (memory == "lfuse") return "Биты часов и запуска";
    if (memory == "hfuse") return "Watchdog, SPI, загрузчик";
    if (memory == "efuse") return "BOD и дополнительные биты";
    if (memory == "lock") return "Блокировка";
    return memory;
}

bool parse_fuse_hex(const std::string& text, std::uint8_t& value) {
    std::string found;
    for (std::size_t i = 0; i + 2 < text.size(); ++i) {
        if (text[i] != '0' || (text[i + 1] != 'x' && text[i + 1] != 'X')) continue;
        std::size_t j = i + 2;
        std::string digits;
        while (j < text.size() && std::isxdigit(static_cast<unsigned char>(text[j]))) digits += text[j++];
        if (!digits.empty() && digits.size() <= 2) found = digits;
        i = j == 0 ? i : j - 1;
    }
    if (found.empty()) {
        // avrdude may print the bare value, one line "62".
        std::istringstream lines(text);
        std::string line;
        while (std::getline(lines, line)) {
            while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back()))) line.pop_back();
            std::size_t start = 0;
            while (start < line.size() && std::isspace(static_cast<unsigned char>(line[start]))) ++start;
            line = line.substr(start);
            if (line.empty() || line.size() > 2) continue;
            if (std::all_of(line.begin(), line.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; })) {
                found = line;
            }
        }
    }
    if (found.empty()) return false;
    value = static_cast<std::uint8_t>(std::strtoul(found.c_str(), nullptr, 16));
    return true;
}

std::string avr_fuse_bits(const std::string& part, const std::string& memory, std::uint8_t value) {
    std::vector<std::string> lines;
    const std::string p = lower(part);
    const bool tiny = !p.empty() && (p[0] == 't' || p.rfind("attiny", 0) == 0);
    auto bit = [&](int b, const char* name, const char* when_zero, const char* when_one) {
        const int v = (value >> b) & 1;
        lines.push_back(std::string(name) + "=" + std::to_string(v) + ": " + (v ? when_one : when_zero));
    };
    auto bod_text = [](int bod) {
        if (bod == 7) return std::string("1.8 В");
        if (bod == 6) return std::string("2.7 В");
        if (bod == 5) return std::string("4.3 В");
        return std::string("зарезервировано");
    };
    if (memory == "lfuse") {
        bit(7, "CKDIV8", "тактовая делится на 8", "без деления тактовой");
        bit(6, "CKOUT", "тактовая выводится на пин CKOUT", "вывод тактовой выключен");
        const int cksel = value & 0x0F;
        std::string clock;
        switch (cksel) {
        case 0: clock = "внешний кварц/резонатор"; break;
        case 1: clock = "внешний тактовый вход"; break;
        case 2: clock = "внутренний RC 8 МГц"; break;
        case 3: clock = "внутренний RC 128 кГц"; break;
        case 4: clock = "внешний источник 32 кГц"; break;
        case 5: clock = "внешний кварц, полный размах"; break;
        case 6: clock = "внешний кварц, малый размах"; break;
        case 7: clock = "внешний конденсатор"; break;
        default: clock = "внутренний RC 8 МГц (быстрый старт)"; break;
        }
        lines.push_back("CKSEL=" + std::to_string(cksel) + ": " + clock);
        lines.push_back("SUT=" + std::to_string((value >> 4) & 3) + ": время запуска тактовой");
    } else if (memory == "hfuse") {
        if (tiny) {
            bit(7, "RSTDISBL", "сброс работает", "сброс отключён: пин занят под ввод-вывод");
            bit(6, "DWEN", "debugWIRE выключен", "debugWIRE включён");
            bit(5, "SPIEN", "SPI-программирование включено", "SPI-программирование ОТКЛЮЧЕНО");
            bit(4, "WDTON", "watchdog всегда включён", "watchdog по умолчанию выключен");
            bit(3, "EESAVE", "EEPROM сохраняется при стирании", "EEPROM стирается вместе с чипом");
            const int bod = value & 0x07;
            lines.push_back("BODLEVEL=" + std::to_string(bod) + ": " + bod_text(bod));
        } else {
            bit(7, "OCDEN", "OCD/debugWIRE включён", "OCD выключен");
            bit(6, "JTAGEN", "JTAG включён", "JTAG выключен");
            bit(5, "SPIEN", "SPI-программирование включено", "SPI-программирование ОТКЛЮЧЕНО");
            bit(4, "WDTON", "watchdog всегда включён", "watchdog по умолчанию выключен");
            bit(3, "EESAVE", "EEPROM сохраняется при стирании", "EEPROM стирается вместе с чипом");
            const int bootsz = (value >> 1) & 3;
            lines.push_back("BOOTSZ=" + std::to_string(bootsz) + ": размер загрузчика (0: наибольший, 3: наименьший)");
            bit(0, "BOOTRST", "старт с загрузчика", "старт с адреса 0x0000");
        }
    } else if (memory == "efuse") {
        const int bod = (value >> 5) & 7;
        lines.push_back("BODLEVEL=" + std::to_string(bod) + ": " + bod_text(bod));
        bit(0, "SELFPRGEN", "самопрограммирование разрешено", "самопрограммирование запрещено");
    } else if (memory == "lock") {
        const int lb = value & 3;
        lines.push_back("LB=" + std::to_string(lb) + ": " +
                        (lb == 3 ? "без защиты" : lb == 2 ? "запись запрещена"
                                                        : lb == 0 ? "запись и проверка запрещены"
                                                                  : "зарезервировано"));
        lines.push_back("BLB0=" + std::to_string((value >> 2) & 3) + ": защита секции приложения (3: нет)");
        lines.push_back("BLB1=" + std::to_string((value >> 4) & 3) + ": защита секции загрузчика (3: нет)");
    }
    std::string out;
    for (const std::string& line : lines) out += (out.empty() ? "" : "\n") + line;
    return out;
}

Request option_read_request(Request req) {
    req.target.flash.offset = kStm32OptionAddress;
    req.target.flash.size = kStm32OptionSize;
    return req;
}

std::string stm32_option_text(const std::vector<std::uint8_t>& bytes) {
    if (bytes.size() < 4) return "option bytes не прочитаны";
    auto hex8 = [](std::uint8_t v) {
        std::ostringstream out;
        out << "0x" << std::hex << std::setw(2) << std::setfill('0') << static_cast<int>(v);
        return out.str();
    };
    const std::uint8_t rdp = bytes[0];
    const std::uint8_t user = bytes[2];
    std::vector<std::string> lines;
    if (rdp == 0xA5) lines.push_back("RDP = " + hex8(rdp) + ": защита от чтения выключена");
    else if (rdp == 0xBB) lines.push_back("RDP = " + hex8(rdp) + ": уровень 1, чтение защищено (снимается только полным стиранием)");
    else lines.push_back("RDP = " + hex8(rdp) + ": уровень защиты неизвестен");
    if (bytes[1] != static_cast<std::uint8_t>(~rdp)) {
        lines.push_back("RDP: дополнение не совпадает (" + hex8(bytes[1]) + ") - данные могли быть прочитаны неверно");
    }
    lines.push_back("USER = " + hex8(user) + ":");
    lines.push_back(std::string("  nRST_STOP=") + (((user >> 7) & 1) ? "1: без сброса при входе в Stop"
                                                                     : "0: сброс при входе в Stop"));
    lines.push_back(std::string("  nRST_STDBY=") + (((user >> 6) & 1) ? "1: без сброса при входе в Standby"
                                                                      : "0: сброс при входе в Standby"));
    lines.push_back(std::string("  WDG_SW=") + (((user >> 5) & 1) ? "1: watchdog программный (можно отключить)"
                                                                   : "0: watchdog аппаратный (всегда включён)"));
    lines.push_back("  прочие биты USER (BOR_LEV и др.) = " + hex8(user & 0x1F) + ", см. PM0075");
    if (bytes[3] != static_cast<std::uint8_t>(~user)) {
        lines.push_back("USER: дополнение не совпадает (" + hex8(bytes[3]) + ") - данные могли быть прочитаны неверно");
    }
    std::string out;
    for (const std::string& line : lines) out += (out.empty() ? "" : "\n") + line;
    return out;
}



// J-Link prints these when it could not connect or program, and still exits with 0.
bool jlink_failure(const std::string& line) {
    const std::string l = lower(line);
    auto has = [&l](const char* s) { return l.find(s) != std::string::npos; };
    return has("failed") || has("cannot connect") || has("could not connect") || has("no emulators found") ||
           has("could not open") || has("error:");
}

static job::Log with_hints(const std::string& backend, const job::Log& log) {
    return [backend, log](const std::string& line) {
        log(line);
        const std::string hint = diagnose(backend, line);
        if (!hint.empty()) log(hint);
    };
}

std::string diagnose(const std::string& backend, const std::string& line) {
    const std::string l = lower(line);
    auto has = [&l](const char* s) { return l.find(s) != std::string::npos; };
    if (has("permission denied") || has("access denied") || (has("cannot access") && has("tty"))) {
        return "подсказка: нет прав на устройство. Добавьте пользователя в группу uucp (Arch) или dialout (Debian/Ubuntu) и настройте правила udev.";
    }
    if (backend == "openocd") {
        if (has("no device found") || has("unable to open ftdi") || has("open failed")) {
            return "подсказка: программатор не найден. Проверьте USB-кабель, питание платы и права на устройство.";
        }
        if (has("target not examined") || has("target not halted") || has("unable to halt")) {
            return "подсказка: микроконтроллер не отвечает. Проверьте провода SWD/JTAG, питание, а также кнопку reset и режим загрузки.";
        }
        if (has("timed out") || has("timeout")) {
            return "подсказка: таймаут при записи флеша. Попробуйте меньшую скорость адаптера (adapter speed) или проверьте провода.";
        }
        if (has("init mode failed")) {
            return "подсказка: не удалось подключиться к цели. Проверьте конфигурацию интерфейса и цели.";
        }
    }
    if (backend == "avrdude") {
        if (has("not in sync") || has("stk500_recv") || has("stk500v2_recv")) {
            return "подсказка: программатор не отвечает. Проверьте порт, скорость (-b) и режим загрузки платы.";
        }
        if (has("can't open device") || has("cannot open")) {
            return "подсказка: порт не открылся. Проверьте, что он существует и не занят монитором порта.";
        }
        if (has("verification error")) {
            return "подсказка: проверка записи не прошла. Попробуйте меньшую скорость или перепрошейте.";
        }
    }
    if (backend == "jlink") {
        if (has("could not connect") || has("cannot connect") || has("connecting to target failed")) {
            return "подсказка: J-Link не подключается к цели. Проверьте SWD-провода, питание и тип интерфейса.";
        }
        if (has("no emulators found") || (has("could not open") && has("jlink"))) {
            return "подсказка: J-Link не найден. Проверьте USB-кабель и права на устройство.";
        }
    }
    if (backend == "dfu") {
        if (has("no dfu capable usb device")) {
            return "подсказка: плата не в режиме DFU. Переведите её в загрузчик (BOOT0) и подключите заново.";
        }
    }
    if (backend == "esptool" || backend == "esp") {
        if (has("failed to connect")) {
            return "подсказка: ESP32 не входит в режим загрузки. Зажмите BOOT при старте и проверьте порт.";
        }
    }
    return {};
}

bool needs_port(const std::string& backend) {
    return backend == "avrdude" || backend == "esptool" || backend == "esp";
}

bool choose_port(const std::string& backend, const std::string& requested, const std::string& target_port,
                 const std::vector<std::string>& ports, std::string& port, std::string& error) {
    port = !requested.empty() ? requested : target_port;
    if (!port.empty()) return true;
    if ((backend == "esptool" || backend == "esp") && ports.size() == 1) {
        port = ports.front();
        return true;
    }
    error = "порт не выбран: выберите порт в настройках (Порт) или в окне «Программаторы»";
    if (ports.empty()) {
        error += ". Порты не найдены: подключите программатор или плату";
    } else {
        error += ". Найденные порты: ";
        for (std::size_t i = 0; i < ports.size(); ++i) error += (i ? ", " : "") + ports[i];
    }
    return false;
}

int run(const Request& req, const job::Log& log) {
    Request r = req;
    if (r.backend.empty()) r.backend = default_backend(r.target);
    if (needs_port(r.backend)) {
        std::string port;
        std::string error;
        if (!choose_port(r.backend, r.port, r.target.avrdude.port, probe::serial_ports(), port, error)) {
            log(error);
            return -1;
        }
        r.port = port;
    }
    if (r.backend == "esp") {
        esp::loader::Options options;
        options.port = !r.port.empty() ? r.port : r.target.avrdude.port;
        options.baud = r.baud > 0 ? r.baud : (r.target.esptool.baud > 0 ? r.target.esptool.baud : 115200);
        options.verify = r.verify;
        options.reset = r.reset;
        if (!r.image.parts.empty()) {
            options.parts = r.image.parts;
        } else if (!r.image.bin.empty()) {
            options.parts.emplace_back(r.target.esptool.offset, r.image.bin);
        }
        const std::string printable = command(r);
        if (printable.empty()) {
            log("прошивка: нет образа ESP32 (соберите проект)");
            return -1;
        }
        log("$ " + printable);
        return esp::loader::flash(options, with_hints(r.backend, log));
    }
    if (r.tool.empty()) {
        const std::string wanted = tool_name(r.backend);
        if (!wanted.empty()) {
            const std::string found = find_tool(wanted);
            if (!found.empty()) r.tool = found;
        }
        if (r.backend == "esptool" && (r.tool.empty() || find_tool("esptool").empty())) {
            const std::string py = find_tool("esptool.py");
            if (!py.empty()) r.tool = py;
        }
    }
    if (r.backend == "jlink") {
        const std::string dir = r.out_dir.empty() ? std::string(".") : r.out_dir;
        std::error_code ec;
        fs::create_directories(fs::u8path(dir), ec);
        std::ofstream script(fs::u8path(dir) / "flash.jlink", std::ios::binary | std::ios::trunc);
        if (!script) {
            log("не удалось записать скрипт J-Link в " + dir);
            return -1;
        }
        script << jlink_script(r);
    }
    const std::vector<std::string> argv = command_argv(r);
    if (argv.empty()) {
        log("прошивка: в описании цели нет нужных настроек (" + r.backend + ") или не собран образ");
        return -1;
    }
    if (!r.tool.empty() || available(r.backend)) {
        log("$ " + join(argv));
        const job::Log hinted = with_hints(r.backend, log);
        bool reported = false;
        const job::Log watched = [&reported, &hinted, &r](const std::string& line) {
            if (r.backend == "jlink" && jlink_failure(line)) reported = true;
            hinted(line);
        };
        const int rc = job::run_argv(argv, watched);
        if (rc == 0 && reported) {
            log("прошивка не удалась: в выводе J-Link есть ошибка, хотя программа вернула 0");
            return 1;
        }
        return rc;
    }
    log("не найдена программа " + tool_name(r.backend) + ". Установите её или укажите путь в настройках.");
    return -1;
}

int reset(const Request& req, bool resume, const job::Log& log) {
    Request r = req;
    if (r.backend.empty()) r.backend = default_backend(r.target);
    if (reset_command(r, resume).empty()) {
        log("сброс без прошивки не поддерживается для бэкенда " + r.backend);
        return -1;
    }
    if (!available(r.backend)) {
        log("не найдена программа " + tool_name(r.backend) + ". Установите её или укажите путь в настройках.");
        return -1;
    }
    if (needs_port(r.backend)) {
        std::string port;
        std::string error;
        if (!choose_port(r.backend, r.port, r.target.avrdude.port, probe::serial_ports(), port, error)) {
            log(error);
            return -1;
        }
        r.port = port;
    }
    if (r.backend == "jlink") {
        const std::string dir = r.out_dir.empty() ? std::string(".") : r.out_dir;
        std::error_code ec;
        fs::create_directories(fs::u8path(dir), ec);
        std::ofstream script(fs::u8path(op_script_path(r)), std::ios::binary | std::ios::trunc);
        if (!script) {
            log("не удалось записать скрипт J-Link в " + dir);
            return -1;
        }
        script << op_script(r, resume ? Op::Resume : Op::Reset);
    }
    const std::vector<std::string> argv = reset_command_argv(r, resume);
    log("$ " + join(argv));
    return job::run_argv(argv, with_hints(r.backend, log));
}

} // namespace flash
