#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// Port of ESP-IDF's components/partition_table/gen_esp32part.py: CSV to binary partition table and back.
namespace esp::partition {

struct Options {
    bool quiet = false;
    bool md5 = true;                   // append the MD5 record (not --disable-md5sum)
    bool verify = true;                // not --no-verify
    std::string secure;                // "", "v1" or "v2"
    std::uint32_t offset = 0x8000;     // partition table offset
    std::int64_t primary_bootloader_offset = -1;   // -1 when not given
    std::int64_t recovery_bootloader_offset = -1;  // -1 when not given
    std::string flash_size;            // "", or "1MB" ... "128MB"
    std::vector<std::string> extra_subtypes;  // "type,subtype,0xNN" entries
};

// Receives the status and critical messages of the generator (both go to stderr in the Python tool).
using Log = std::function<void(const std::string& message, bool critical)>;

// Converts `input` (CSV text or a binary table) into `output`. A binary table becomes CSV text, a CSV becomes binary.
// On failure `error` holds the message the Python tool prints (its InputError).
bool convert(const std::vector<std::uint8_t>& input, const Options& options, const Log& log,
             std::vector<std::uint8_t>& output, bool& output_is_text, std::string& error);

// What parttool.py's get_partition_info looks for: a name, a type and subtype (all of them with part_list), or the
// default boot partition (factory, then ota_0 ...). Values are as written on the command line.
struct Selector {
    std::string name;
    std::string type;
    std::string subtype;
    bool boot_default = false;
    bool part_list = false;
};

// The `--info` line of parttool.py: the requested fields of the selected partitions, space separated. `line` stays
// empty when nothing matches (the Python tool prints nothing then). Returns false with `error` set when the
// table cannot be read.
bool partition_info(const std::vector<std::uint8_t>& table, const Options& options, const Selector& selector,
                    const std::vector<std::string>& fields, std::string& line, std::string& error);

} // namespace esp::partition
