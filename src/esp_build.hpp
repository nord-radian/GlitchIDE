#pragma once

#include <string>

#include "job.hpp"

// Assembly of an ESP32 firmware with our own build logic: the Kconfig configuration, the error code
// tables, every compilation unit, the archives, the linker scripts, the link itself and the images.
// The target description lives in targets/esp32/*.json (component list, sources, flags, link order).
namespace espbuild {

struct Options {
    std::string target_dir;    // targets/esp32: app.json, bootloader.json
    std::string idf_root;      // ESP-IDF source tree, only components/ and Kconfig files are read
    std::string toolchain_dir; // folder with xtensa-esp32-elf-gcc, empty: from PATH
    std::string project_dir;   // project folder with src/ and sdkconfig
    std::string main_dir;      // sources of the main component, empty: project_dir/src
    std::string out_dir;       // build folder
    std::string sdkconfig;     // project configuration, empty: project_dir/sdkconfig
    std::string app_name;      // base name of .elf, .bin, .map
    int jobs = 0;              // parallel compilations, 0: number of CPUs
    std::string opt;           // optimisation flags of the settings, empty: the project's own
    std::string c_std;         // C standard of the settings, empty: the target's
    bool debug = false;        // -g for the project's sources
    bool extra_warnings = false; // -Wextra for the project's sources
    std::string cflags;        // extra compile flags of the project's sources, separated by spaces
    std::string ldflags;       // extra link flags of the application, separated by spaces
    // ESP-IDF chip parameters (from the target description).
    std::string idf_target = "esp32";
    std::string arch = "xtensa"; // "xtensa" or "riscv"
    std::string ld_dir = "esp32";
    std::string soc_dir = "esp32";
    std::string efuse_target = "esp32";
    std::string compiler_prefix = "xtensa-esp32-elf-";
    std::vector<std::string> rom_ld; // ROM linker scripts; empty = ESP32 default
    std::vector<std::string> idf_arch_flags; // arch-specific flags; empty = ESP32 Xtensa default
};

struct Result {
    std::string elf;
    std::string bin;
    std::string map;
    std::string bootloader;   // bootloader/bootloader.bin
    std::string partitions;   // partition_table/partition-table.bin
    std::string flash_args;   // offsets and files for flashing
};

// Builds the application and its bootloader. Returns 0 on success; compiler output goes to `log`.
int build(const Options& options, const job::Log& log, Result& out);

} // namespace espbuild
