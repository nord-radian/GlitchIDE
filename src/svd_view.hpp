#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "svd.hpp"

// Texts and filters of the peripheral window. No SDL here: core-test uses them directly.
namespace svdview {

// Indexes into device.peripherals whose name contains `query` (case-insensitive; empty matches all),
// sorted by group, then by name, so that peripherals of one group are next to each other.
std::vector<std::size_t> filter_peripherals(const svd::Device& device, const std::string& query);

// "UARTCFG[0].CTRL" inside a cluster, the plain name otherwise.
std::string register_name(const svd::Register& reg);

// "0x" and at least one hex digit per 4 bits of `bits`: hex(1, 32) == "0x00000001", hex(3, 1) == "0x1".
std::string hex(std::uint64_t value, unsigned bits);

// "[7:0]" for a field, "[3]" for one bit.
std::string field_bits(unsigned lsb, unsigned width);

// The register line of the list: "CR  0x40000000  сброс 0x00000001".
std::string register_line(const svd::Register& reg);

// The value of a register as it is shown. Live values come from the board, the rest is the reset value.
struct Value {
    std::uint64_t value = 0;
    bool live = false;
};

// Reads the 32-bit word at `address` from the board. Not connected yet: always empty.
// When the debug session is attached, this reads it with -data-read-memory-bytes ADDR 4 (src/debug_session.hpp).
std::optional<std::uint32_t> read_register(std::uint64_t address);

// The live value when the board gives one, the reset value otherwise.
Value register_value(const svd::Register& reg);

// "с платы" for a live value, "ресет, не с платы" for the reset value.
std::string source_text(const Value& value);

} // namespace svdview
