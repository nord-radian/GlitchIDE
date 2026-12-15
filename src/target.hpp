#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace target {

// A memory region of the target (FLASH, RAM).
struct Region {
    std::string name;
    std::uint64_t origin = 0;
    std::uint64_t length = 0;
};

// Where the vendor SDK comes from: a zip archive over HTTP, or a git repository.
struct SdkSource {
    std::string kind;   // "zip" or "git"
    std::string url;
    std::string rev;    // git tag or branch, optional
    std::string commit; // exact commit to check out after cloning, optional
    std::string root;   // folder inside the SDK that holds the example and the sources
    std::vector<std::string> submodules; // submodule paths to initialize, empty: none
    std::string sha256; // digest of the zip archive; checked before unpacking, empty: not checked
};

// Toolchain archive for one operating system.
struct Download {
    std::string os;        // "linux" or "windows"
    std::string url;
    std::string extension; // ".tar.xz" or ".zip"
};

// OpenOCD connection for a target: the interface and target config names are
// paths inside OpenOCD's scripts folder, e.g. "interface/stlink.cfg".
struct OpenOcdConfig {
    std::string interface;
    std::string target;
    std::string transport;   // "swd", "hla_swd", "jtag"; optional
    int adapter_speed = 0;    // kHz, 0: OpenOCD default
};

// J-Link connection. The device name is what JLinkExe accepts with -device.
struct JLinkConfig {
    std::string device;
    std::string interface = "SWD";
    int speed = 0; // kHz, 0: J-Link default
};

// Where the image goes and how big the flash is, for backends that take an address.
struct FlashConfig {
    std::uint64_t offset = 0;
    std::string algorithm; // flash algorithm file, optional
    std::uint64_t size = 0;
    std::string command; // custom flash command; $IMAGE/$HEX/$BIN/$ELF placeholders
};

// avrdude settings for AVR parts.
struct AvrdudeConfig {
    std::string programmer; // usbasp, arduino, jtag3
    std::string part;       // m328p, t85
    int baud = 0;
    std::string port;       // fixed port, empty: picked in the IDE
};

// esptool settings for ESP32.
struct EsptoolConfig {
    int baud = 0;
    std::string flash_mode; // dio, qio
    std::uint64_t offset = 0x10000; // application offset when only the app image is flashed
};

// One physical pin and its selectable functions (from target JSON).
struct Pin {
    std::string name;                 // PA0, PB3, GPIO2
    std::string port;                 // A, B, C or empty
    int index = -1;                   // bit/index inside port, or GPIO number
    std::vector<std::string> functions; // GPIO_Input, GPIO_Output, ADC, UART_TX, ...
    int adc_channel = -1;             // -1 when not ADC
    bool input_only = false;          // e.g. ESP32 GPIO34-39
    std::string notes;
};

// USB DFU settings (Milandr bootloader, STM32 DFU).
struct DfuConfig {
    std::string vid;
    std::string pid;
    int alt = 0;
    std::uint64_t offset = 0;
};

// Description of one microcontroller, from targets/<name>.json.
struct Target {
    std::string name;   // file name without extension, used as the target id in projects
    std::string id;     // identifier for output files
    std::string engine; // build engine: empty for a bare-metal project, "esp-idf" for ESP32
    std::string vendor;
    std::string family;   // product family, e.g. "STM32F1", "K1921VK0x"; optional
    std::string idcode;   // JTAG/SWD IDCODE of the chip, hex; optional
    std::string provenance; // where the chip data come from (pack, SDK, datasheet); optional
    std::string mcu;
    std::string core;
    std::string status;
    std::string svd;    // path to the SVD file, relative to the SDK or absolute
    std::string template_name; // project template folder under templates/, e.g. "stm32f1"; optional
    std::string compiler_tool; // tool of tools/manifest.json that holds the compiler, e.g. "xtensa-esp32-elf"; optional
    // ESP-IDF chip parameters (engine "esp-idf").
    std::string idf_target;          // esp32, esp32s2, esp32s3, esp32c3, esp32c6
    std::string ld_dir;              // ld subfolder name, e.g. "esp32"
    std::vector<std::string> rom_ld; // ROM linker script names
    std::string soc_dir;             // components/soc/<soc_dir>
    std::string efuse_target;        // efuse target name
    std::vector<std::string> idf_arch_flags; // arch-specific compile/link flags for ESP-IDF engine
    std::string prefix; // toolchain prefix, e.g. "arm-none-eabi-"
    std::string std = "gnu11";
    std::vector<std::string> arch_flags;
    std::vector<std::string> defines;
    std::vector<std::string> c_flags;
    std::vector<std::string> include_dirs;
    std::vector<std::string> sources;
    std::vector<std::string> link_flags;
    std::vector<std::string> outputs;
    std::vector<std::string> debug_probe; // "jlink", "openocd", "stlink", "cmsis-dap", "dfu"
    std::string linker_script;
    std::string app_main;
    std::string release_opt;
    std::vector<Region> regions;
    int core_irq_count = 0;  // external interrupts of the chip (vector table entries after SysTick); 0: none
    std::vector<Download> downloads;
    SdkSource sdk;
    OpenOcdConfig openocd;
    JLinkConfig jlink;
    FlashConfig flash;
    AvrdudeConfig avrdude;
    EsptoolConfig esptool;
    DfuConfig dfu;
    std::vector<Pin> pins;
};

// Toolchain archive for the operating system this build runs on, null when there is none.
const Download* download_for_this_os(const Target& t);

bool load(const std::string& path, Target& out, std::string& error);

// Names of the targets in a folder (file names without extension), sorted.
std::vector<std::string> list(const std::string& dir);

// Command line of the OpenOCD GDB server. The ports are set explicitly so that
// two sessions do not collide. Empty when the target has no OpenOCD config.
std::vector<std::string> openocd_server_argv(const Target& t, int gdb_port, int telnet_port, int tcl_port);

// Command line of J-Link GDB Server for the target's device. Empty when the target has no J-Link device.
std::vector<std::string> jlink_server_argv(const Target& t, int gdb_port);

// True when a server log line says it accepts gdb connections (OpenOCD or J-Link).
bool server_ready_line(const std::string& line, int gdb_port);
// True when a server log line reports that the probe or target could not be reached.
bool server_failure_line(const std::string& line);

} // namespace target
