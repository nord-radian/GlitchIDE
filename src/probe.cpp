#include "probe.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <map>

namespace fs = std::filesystem;

namespace probe {

namespace {

struct KnownUsb {
    const char* vid;
    const char* pid;
    const char* kind;
    const char* name;
};

// Programmers, debug probes and serial bridges of the supported families.
const KnownUsb kKnownUsb[] = {
    // ST-Link (STM32, NIIET, Milandr via ST-Link)
    {"0483", "3744", "stlink", "ST-Link/V1"},
    {"0483", "3748", "stlink", "ST-Link/V2"},
    {"0483", "374b", "stlink", "ST-Link/V2-1"},
    {"0483", "374d", "stlink", "ST-Link/V2-1 (bootloader)"},
    {"0483", "374e", "stlink", "ST-Link/V3"},
    {"0483", "374f", "stlink", "ST-Link/V3"},
    {"0483", "3752", "stlink", "ST-Link/V3"},
    {"0483", "3753", "stlink", "ST-Link/V3"},
    {"0483", "3754", "stlink", "ST-Link/V3"},
    // SEGGER J-Link
    {"1366", "0101", "jlink", "J-Link"},
    {"1366", "0105", "jlink", "J-Link"},
    {"1366", "1015", "jlink", "J-Link"},
    {"1366", "1020", "jlink", "J-Link Plus"},
    {"1366", "1051", "jlink", "J-Link"},
    {"1366", "1061", "jlink", "J-Link"},
    // CMSIS-DAP
    {"0d28", "0204", "cmsis-dap", "CMSIS-DAP (mbed)"},
    {"c251", "f001", "cmsis-dap", "CMSIS-DAP (DAPLink)"},
    {"1209", "da10", "cmsis-dap", "CMSIS-DAP"},
    // USBasp
    {"16c0", "05dc", "usbasp", "USBasp"},
    // DFU bootloaders
    {"0483", "df11", "dfu", "STM32 DFU"},
    // ESP32 USB-JTAG/serial
    {"303a", "1001", "serial", "ESP32 USB-JTAG/Serial"},
    // Serial bridges commonly used by boards
    {"10c4", "ea60", "serial", "CP2102 (ESP32/AVR)"},
    {"10c4", "ea70", "serial", "CP2105"},
    {"1a86", "7523", "serial", "CH340"},
    {"1a86", "55d4", "serial", "CH9102"},
    {"0403", "6001", "serial", "FTDI FT232"},
    {"0403", "6010", "serial", "FTDI FT2232"},
    {"0403", "6014", "serial", "FTDI FT232H"},
    {"2341", "0001", "serial", "Arduino"},
    {"2341", "0010", "serial", "Arduino"},
    {"2341", "0043", "serial", "Arduino Uno"},
    {"239a", "8001", "serial", "Adafruit"},
};

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    std::string text;
    std::getline(in, text);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) text.pop_back();
    return text;
}

const KnownUsb* known(const std::string& vid, const std::string& pid) {
    const std::string v = lower(vid);
    const std::string p = lower(pid);
    for (const KnownUsb& k : kKnownUsb) {
        if (v == k.vid && p == k.pid) return &k;
    }
    return nullptr;
}

} // namespace

std::string usb_name(const std::string& vid, const std::string& pid) {
    const KnownUsb* k = known(vid, pid);
    return k ? k->name : std::string();
}

std::string usb_kind(const std::string& vid, const std::string& pid) {
    const KnownUsb* k = known(vid, pid);
    return k ? k->kind : std::string();
}

#ifndef _WIN32

namespace {

// The USB device directory a sysfs path belongs to: the nearest parent with idVendor.
fs::path usb_device_dir(fs::path path) {
    std::error_code ec;
    for (int depth = 0; depth < 8 && !path.empty(); ++depth) {
        if (fs::is_regular_file(path / "idVendor", ec)) return path;
        if (!path.has_parent_path() || path.parent_path() == path) break;
        path = path.parent_path();
    }
    return {};
}

std::map<std::string, std::string> tty_ports() {
    std::map<std::string, std::string> by_device; // canonical USB device dir -> /dev/tty*
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator("/sys/class/tty", ec)) {
        const std::string name = entry.path().filename().string();
        if (name.rfind("ttyACM", 0) != 0 && name.rfind("ttyUSB", 0) != 0) continue;
        const fs::path device = entry.path() / "device";
        if (!fs::exists(device, ec)) continue;
        const fs::path real = fs::canonical(device, ec);
        if (ec) continue;
        const fs::path usb = usb_device_dir(real);
        if (usb.empty()) continue;
        by_device[usb.string()] = "/dev/" + name;
    }
    return by_device;
}

} // namespace

std::vector<UsbDevice> usb_devices() {
    std::vector<UsbDevice> out;
    std::error_code ec;
    const std::map<std::string, std::string> ports = tty_ports();
    const fs::path root = "/sys/bus/usb/devices";
    for (const auto& entry : fs::directory_iterator(root, ec)) {
        const fs::path dir = entry.path();
        const std::string vid = read_file(dir / "idVendor");
        const std::string pid = read_file(dir / "idProduct");
        if (vid.empty() || pid.empty()) continue;
        UsbDevice d;
        d.vid = vid;
        d.pid = pid;
        d.manufacturer = read_file(dir / "manufacturer");
        d.product = read_file(dir / "product");
        d.serial = read_file(dir / "serial");
        d.bus = read_file(dir / "busnum");
        d.address = read_file(dir / "devnum");
        const auto port = ports.find(fs::canonical(dir, ec).string());
        if (port != ports.end()) d.port = port->second;
        out.push_back(std::move(d));
    }
    std::sort(out.begin(), out.end(), [](const UsbDevice& a, const UsbDevice& b) {
        return a.vid + a.pid + a.bus + a.address < b.vid + b.pid + b.bus + b.address;
    });
    return out;
}

std::vector<std::string> serial_ports() {
    std::vector<std::string> out;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator("/sys/class/tty", ec)) {
        const std::string name = entry.path().filename().string();
        if (name.rfind("ttyACM", 0) != 0 && name.rfind("ttyUSB", 0) != 0) continue;
        if (!fs::exists(entry.path() / "device", ec)) continue;
        out.push_back("/dev/" + name);
    }
    std::sort(out.begin(), out.end());
    return out;
}

#else // _WIN32

#include <windows.h>

std::vector<UsbDevice> usb_devices() {
    // Minimal: no USB VID/PID enumeration yet. Serial ports are listed separately.
    return {};
}

std::vector<std::string> serial_ports() {
    std::vector<std::string> out;
    char target[256];
    for (int i = 1; i <= 256; ++i) {
        std::string name = "COM" + std::to_string(i);
        if (QueryDosDeviceA(name.c_str(), target, sizeof(target)) != 0) {
            out.push_back(name);
        }
    }
    std::sort(out.begin(), out.end(), [](const std::string& a, const std::string& b) {
        auto num = [](const std::string& s) { return std::atoi(s.c_str() + 3); };
        return num(a) < num(b);
    });
    return out;
}

#endif

std::vector<Programmer> programmers() {
    std::vector<Programmer> out;
    for (const UsbDevice& d : usb_devices()) {
        const std::string kind = usb_kind(d.vid, d.pid);
        if (kind.empty() && d.port.empty()) continue;
        Programmer p;
        p.kind = kind.empty() ? "serial" : kind;
        p.name = usb_name(d.vid, d.pid);
        if (p.name.empty()) p.name = d.product.empty() ? ("USB " + d.vid + ":" + d.pid) : d.product;
        p.vid_pid = d.vid + ":" + d.pid;
        p.port = d.port;
        p.serial = d.serial;
        out.push_back(std::move(p));
    }
    return out;
}

} // namespace probe
