#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "job.hpp"

// Native ESP32 serial bootloader protocol (SLIP over UART), the C++ replacement
// for esptool. The protocol is the one implemented by the ROM loader:
//   request:  0x00, opcode, size (2), checksum (4), payload
//   response: 0x01, opcode, size (2), value (4), payload
// Frames are SLIP-delimited with 0xC0.
namespace esp {
namespace loader {

// Opcodes used for flashing.
constexpr std::uint8_t kCmdFlashBegin = 0x02;
constexpr std::uint8_t kCmdFlashData = 0x03;
constexpr std::uint8_t kCmdFlashEnd = 0x04;
constexpr std::uint8_t kCmdSync = 0x08;
constexpr std::uint8_t kCmdChangeBaud = 0x0F;
constexpr std::uint8_t kCmdFlashMd5 = 0x13;

// Big flash block is 0x400 bytes for the ESP32 ROM loader.
constexpr std::uint32_t kFlashBlockSize = 0x400;
constexpr std::uint32_t kFlashSectorSize = 0x1000;
constexpr std::uint32_t kChecksumSeed = 0xEF;

// SLIP framing: 0xC0 at both ends, 0xDB 0xDC for 0xC0 and 0xDB 0xDD for 0xDB.
std::vector<std::uint8_t> slip_encode(const std::vector<std::uint8_t>& packet);
// Decodes one SLIP frame (delimiters allowed at both ends). False on a broken escape.
bool slip_decode(const std::vector<std::uint8_t>& framed, std::vector<std::uint8_t>& packet);

// XOR checksum of the ROM, starting from 0xEF.
std::uint32_t checksum(const std::vector<std::uint8_t>& data, std::uint32_t state = kChecksumSeed);

// One request packet, without SLIP framing.
std::vector<std::uint8_t> command_packet(std::uint8_t op, const std::vector<std::uint8_t>& data,
                                        std::uint32_t chk);

struct Response {
    std::uint8_t op = 0;
    std::uint32_t value = 0;
    std::vector<std::uint8_t> data;
};

// Parses one response packet. False when it is not a response (direction byte).
bool parse_response(const std::vector<std::uint8_t>& packet, Response& out);

// True when the status bytes after `data_len` bytes of response data report success.
bool status_ok(const Response& response, std::size_t data_len = 0);

struct Options {
    std::string port;    // /dev/ttyUSB0, /dev/ttyACM0
    int baud = 115200;    // the ROM runs at 115200; higher speeds are not negotiated yet
    bool verify = true;  // compare the MD5 of every written region
    bool reset = true;   // reboot into the application at the end
    // address -> file, written in this order
    std::vector<std::pair<std::uint64_t, std::string>> parts;
};

// Enters the ROM bootloader over DTR/RTS, writes the images and reboots.
// Returns 0 on success; all progress and errors go to `log`.
int flash(const Options& options, const job::Log& log);

// MD5 of a memory range, lowercase hex; for the verify step and its tests.
std::string md5_hex(const std::vector<std::uint8_t>& data);

} // namespace loader
} // namespace esp
