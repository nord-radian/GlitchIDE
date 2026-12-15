#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "target.hpp"

// CMSIS-SVD: peripherals, registers and bit fields of a device.
namespace svd {

// One bit field. The access is the field's own or the one inherited from the register.
struct Field {
    std::string name;
    std::string description;
    std::string access;   // read-write, read-only, write-only, ...; empty when unknown
    unsigned lsb = 0;
    unsigned width = 0;
    std::uint64_t mask = 0; // field bits in place: ((1 << width) - 1) << lsb
};

// One register instance. Arrays (dim) and clusters are expanded: each element is a register.
struct Register {
    std::string name;        // %s already replaced by the index
    std::string cluster;     // path of the enclosing clusters, e.g. "UARTCFG[0]"; empty outside clusters
    std::string description;
    std::string access;
    std::uint64_t offset = 0;  // from the peripheral base, cluster offsets included
    std::uint64_t address = 0; // full address: peripheral base + offset
    unsigned size = 32;        // bits: 8, 16, 32 or 64
    std::uint64_t reset_value = 0;
    std::uint64_t reset_mask = 0;
    std::vector<Field> fields;
};

// A peripheral with its registers. derivedFrom is already resolved: the registers are copies.
struct Peripheral {
    std::string name;
    std::string description;
    std::string group;        // groupName
    std::string derived_from; // name of the base peripheral, empty when none
    std::uint64_t base = 0;   // baseAddress
    std::vector<Register> registers;
};

struct Device {
    std::string name;
    std::string vendor;
    std::vector<Peripheral> peripherals;

    const Peripheral* find(const std::string& peripheral) const;
};

// One field of a register value, as shown in the register panel.
struct FieldValue {
    std::string name;
    std::string description;
    std::string access;
    unsigned lsb = 0;
    unsigned width = 0;
    std::uint64_t value = 0; // the field bits, shifted down to bit 0
};

// Parses the text of a .svd file. On failure returns false and sets `error` (in Russian, with a line number).
bool parse(const std::string& xml, Device& out, std::string& error);

// Reads and parses a .svd file; the error names the file.
bool load(const std::string& path, Device& out, std::string& error);

// Finds the SVD file of the target: `svd` is taken from the target, relative to the SDK.
// The SDK folder in the settings is the template folder inside the repository, so the
// path is also looked up in its parents. Returns an empty string when the file is missing.
std::string find_file(const target::Target& t, const std::string& sdk_root);

// Loads the SVD of the target from its SDK folder.
bool load_for_target(const target::Target& t, const std::string& sdk_root, Device& out, std::string& error);

// The fields of `reg` with their values taken from `value`, bits above the register size are ignored.
// A register without fields gives an empty list.
std::vector<FieldValue> decode(std::uint64_t value, const Register& reg);

} // namespace svd
