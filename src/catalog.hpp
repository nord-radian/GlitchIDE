#pragma once

#include <string>
#include <vector>

namespace target {

// One chip in the index: what lists and the chip picker need, without the full description.
struct IndexEntry {
    std::string name;   // target name, the file name without extension
    std::string arch;   // architecture folder: avr, cortex-m3, cortex-m4f, xtensa-lx6
    std::string vendor;
    std::string family;
    std::string mcu;
    std::string core;
    std::string path;   // file relative to the targets folder: cortex-m3/stm32f103c8.json
};

// Scans <dir>/<arch>/*.json (the devices/ folders are skipped) and loads every target.
// Targets that fail to load are listed in `problems` and left out of the result.
std::vector<IndexEntry> scan(const std::string& dir, std::vector<std::string>& problems);

// Writes <dir>/index.json from the scan. Returns false when the folder cannot be written.
bool write_index(const std::string& dir, const std::vector<IndexEntry>& entries, std::string& error);

// Reads <dir>/index.json.
bool read_index(const std::string& dir, std::vector<IndexEntry>& out, std::string& error);

// The text of index.json for the entries, sorted by name.
std::string index_text(std::vector<IndexEntry> entries);

} // namespace target
