#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace analysis {

enum class Kind { Code, ReadOnly, Data, Bss, Other };

struct Region {
    std::string name;
    std::uint64_t origin = 0;
    std::uint64_t length = 0;
    bool bounded = false;        // origin and length come from the target description
    std::uint64_t used = 0;
    std::uint64_t overflow = 0;  // bytes that do not fit into the region
};

struct Section {
    std::string name;
    std::uint64_t addr = 0;
    std::uint64_t size = 0;
    Kind kind = Kind::Other;
};

struct Symbol {
    std::string name;
    std::uint64_t addr = 0;
    std::uint64_t size = 0;
    bool code = false;
};

// Bytes one object file (from the linker map) takes in flash and in RAM.
struct ObjectUse {
    std::string object;
    std::uint64_t flash = 0;
    std::uint64_t ram = 0;
};

// Region usage as the linker prints it with --print-memory-usage.
struct Usage {
    std::string name;
    std::uint64_t used = 0;
    std::uint64_t size = 0;
};

struct Input {
    std::string elf;
    std::string map;
    std::string bin;
    std::vector<Region> regions;   // memory regions of the target
    std::vector<std::string> log;  // output of the last build
};

struct Report {
    bool linked = false;         // the ELF file exists
    std::string error;           // what does not fit, empty when everything fits
    std::uint64_t bin_size = 0;  // size of the image the programmer receives
    std::vector<Region> regions;
    std::vector<Section> sections;   // ELF sections, or the sections of the map when not linked; largest first
    std::vector<Symbol> symbols;     // ELF only, largest first
    std::vector<ObjectUse> objects;  // largest first
};

Report build_report(const Input& in);

// Lines "FLASH:  18144 B  112 KB  15.82%" of the linker memory usage table.
std::vector<Usage> parse_usage(const std::vector<std::string>& lines);

// Object files and their section sizes from GNU ld map text.
std::vector<ObjectUse> parse_map_objects(const std::string& map_text);

// Output sections with their addresses and sizes from GNU ld map text.
std::vector<Section> parse_map_sections(const std::string& map_text);

struct DisasmLine {
    std::uint64_t addr = 0;
    bool label = false; // "<name>:" line that starts a function
    std::string bytes;
    std::string text;
};

struct Disassembly {
    std::vector<DisasmLine> lines;
    std::vector<std::pair<std::string, std::size_t>> functions; // name, index of its label line
};

// Parses `objdump -d` output.
Disassembly parse_disasm(const std::vector<std::string>& output);

} // namespace analysis
