#pragma once

#include <string>

// The eFuse table of ESP-IDF: efuse_table_gen.py for any ESP chip (CSV to a C header and a C source).
namespace esp::efuse {

struct Output {
    std::string header;     // include/<name>.h
    std::string source;     // <name>.c
    std::string md5;        // digest of the table, written into both files
};

// `file_name` is the base name of the CSV file (used in the generated files). `idf_target` is the chip
// (esp32, esp32s2, esp32s3, esp32c3, ...); `max_blk_len` is 256, 192 or 128.
bool build_table(const std::string& csv, const std::string& file_name, const std::string& idf_target,
                 int max_blk_len, bool debug, int current_year, Output& out, std::string& error);

} // namespace esp::efuse
