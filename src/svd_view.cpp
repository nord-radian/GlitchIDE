#include "svd_view.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>

namespace svdview {
namespace {

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

} // namespace

std::vector<std::size_t> filter_peripherals(const svd::Device& device, const std::string& query) {
    const std::string q = lower(query);
    std::vector<std::size_t> out;
    for (std::size_t i = 0; i < device.peripherals.size(); ++i) {
        if (q.empty() || lower(device.peripherals[i].name).find(q) != std::string::npos) out.push_back(i);
    }
    std::sort(out.begin(), out.end(), [&](std::size_t a, std::size_t b) {
        const svd::Peripheral& pa = device.peripherals[a];
        const svd::Peripheral& pb = device.peripherals[b];
        if (pa.group != pb.group) return pa.group < pb.group;
        return pa.name < pb.name;
    });
    return out;
}

std::string register_name(const svd::Register& reg) {
    return reg.cluster.empty() ? reg.name : reg.cluster + "." + reg.name;
}

std::string hex(std::uint64_t value, unsigned bits) {
    if (bits < 64) value &= (std::uint64_t(1) << bits) - 1;
    const unsigned digits = std::max(1u, (bits + 3) / 4);
    char buf[32];
    std::snprintf(buf, sizeof buf, "0x%0*llX", static_cast<int>(digits), static_cast<unsigned long long>(value));
    return buf;
}

std::string field_bits(unsigned lsb, unsigned width) {
    if (width <= 1) return "[" + std::to_string(lsb) + "]";
    return "[" + std::to_string(lsb + width - 1) + ":" + std::to_string(lsb) + "]";
}

std::string register_line(const svd::Register& reg) {
    return register_name(reg) + "  " + hex(reg.address, 32) + "  сброс " + hex(reg.reset_value, reg.size);
}

std::optional<std::uint32_t> read_register(std::uint64_t address) {
    (void)address;
    return std::nullopt;
}

Value register_value(const svd::Register& reg) {
    Value v;
    if (const std::optional<std::uint32_t> live = read_register(reg.address)) {
        v.value = *live;
        v.live = true;
    } else {
        v.value = reg.reset_value;
    }
    return v;
}

std::string source_text(const Value& value) {
    return value.live ? std::string("с платы") : std::string("ресет, не с платы");
}

} // namespace svdview
