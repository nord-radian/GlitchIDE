#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace esp {

// A loadable piece of the firmware: where it lives in memory and what it contains.
struct Segment {
    std::uint32_t addr = 0;
    std::vector<std::uint8_t> data;
};

struct ImageOptions {
    std::uint8_t flash_mode = 0;       // 0 qio, 1 qout, 2 dio, 3 dout
    std::uint8_t flash_size_freq = 0;  // high nibble: flash size, low nibble: frequency
    std::uint16_t min_rev_full = 0;
    std::uint16_t max_rev_full = 0xFFFF;
    std::uint32_t elf_sha256_offset = 0;      // where the ELF digest goes in the image; 0 leaves it out
    std::vector<std::uint8_t> elf_sha256;     // 32-byte SHA-256 of the ELF file
    // Flash-mapped (MMU) address ranges. Defaults match ESP32; other chips pass their own.
    std::uint32_t irom_start = 0x400D0000;
    std::uint32_t irom_end = 0x40400000;
    std::uint32_t drom_start = 0x3F400000;
    std::uint32_t drom_end = 0x3F800000;
};

// SHA-256 of a whole file.
bool file_sha256(const std::string& path, std::vector<std::uint8_t>& digest, std::string& error);

// Segments of an ELF32 file: the SHF_ALLOC sections with data. The entry point is returned as well.
bool read_elf_segments(const std::string& path, std::vector<Segment>& segments, std::uint32_t& entry,
                       std::string& error);

// Application image for the ESP32 ROM bootloader, the same bytes as esptool's `elf2image`
// with the default options. Flash-mapped segments are placed on 64 KB MMU page boundaries.
bool make_esp32_image(std::vector<Segment> segments, std::uint32_t entry, const ImageOptions& options,
                      std::vector<std::uint8_t>& out, std::string& error);

} // namespace esp
