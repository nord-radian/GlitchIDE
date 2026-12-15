#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "job.hpp"
#include "compile_db.hpp"
#include "target.hpp"

namespace builder {

// Settings of the build that come from the IDE settings window.
struct Options {
    std::string opt;             // optimisation level, empty: the target's
    std::string c_std;           // C standard, empty: the target's
    bool debug = false;          // -g
    bool extra_warnings = false; // -Wextra
    std::string defines;         // extra defines, separated by spaces (NAME or NAME=VALUE)
    std::string cflags;          // extra compile flags, separated by spaces
    std::string ldflags;         // extra link flags, separated by spaces
    std::string toolchain_dir;   // folder with the compiler, empty: from PATH
};

struct Request {
    target::Target target;
    std::string sdk_root;
    std::string target_dir;   // folder with target json (for local linker scripts)
    std::string project_dir; // empty: build the vendor example itself
    // Linker script inside project_dir; it replaces the target's. A project with its own linker
    // brings its own startup, so the SDK sources of the target are not built. Empty: the target's.
    std::string project_linker;
    std::string out_dir;     // gets obj/, <id>.elf, <id>.hex, <id>.bin, <id>.map
    Options options;
};

struct Result {
    std::string elf;
    std::string hex;
    std::string bin;
    std::string map; // written even when linking fails: the memory map is built from it
};

struct Source {
    std::string path;
    std::string label;  // shown in the log
    std::string object; // path inside obj/
};

struct Plan {
    std::vector<Source> sources;
    std::vector<std::string> includes; // -I folders, in order; project folders go first
    std::string error;                 // empty: the plan is usable
};

// Sources and include folders of the build; nothing is compiled. A file in <project>/sdk/ with
// the same path inside the SDK replaces the SDK file, and the project's include/ and lib/<name>/
// (every subfolder of lib/ is a library) are built with the project.
Plan plan(const Request& req);

// The same compile commands build() runs, for compile_commands.json (clangd).
// Returns an empty list and a reason in `error` when the plan is not usable.
std::vector<compile_db::Unit> compile_units(const Request& req, std::string& error);

// Compiles and links the firmware with the GNU Arm toolchain. Only changed files are
// recompiled. Returns 0 on success; every line of compiler and linker output goes to `log`.
// For ARM targets the linked image is checked (see check_vectors); a broken image is an error.
int build(const Request& req, const job::Log& log, Result& out);

// Checks that an ARM image can boot. `nm_text` is the output of `nm` for the ELF, `vectors` the
// first bytes of the flashed image (the vector table), `flash` the FLASH region of the target
// (null: the address is not checked). Returns an error text in Russian, empty when the image is correct.
std::string check_vectors(const std::string& nm_text, const std::vector<std::uint8_t>& vectors,
                          const target::Region* flash);

} // namespace builder
