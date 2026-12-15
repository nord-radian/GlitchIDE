#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "job.hpp"
#include "target.hpp"

namespace flash {

// Files the IDE built for the target.
struct Image {
    std::string elf;
    std::string hex;
    std::string bin;
    // address -> file pairs, for ESP32 images (bootloader, partition table, app).
    std::vector<std::pair<std::uint64_t, std::string>> parts;
};

struct Request {
    target::Target target;
    Image image;
    std::string out_dir; // for the J-Link commander script
    std::string backend; // empty: pick from the target
    std::string port;    // serial port for avrdude and esptool
    std::string probe_serial; // serial number of the J-Link or ST-Link to use, empty: the first found
    int baud = 0;        // 0: from the target
    bool verify = true;
    bool reset = true;
    bool erase = false;
    std::string tool;    // executable override, empty: from PATH
    // ESP32 image options, override the target when not empty.
    std::string flash_mode;
    std::string flash_freq;
    std::string flash_size;
};

// Parses an ESP-IDF flash_args file: `0x1000 bootloader.bin` lines become
// address/file pairs with `dir` prepended to the file. The first line
// (`--flash-mode dio --flash-freq 40m --flash-size 2MB`) is put into the
// optional outputs.
std::vector<std::pair<std::uint64_t, std::string>> parse_flash_args(
    const std::string& text, const std::string& dir,
    std::string* mode = nullptr, std::string* freq = nullptr, std::string* size = nullptr);

// The backend to use when the request does not force one:
// avrdude for AVR, esptool for ESP32, dfu when the target has DFU ids,
// openocd when the target has an OpenOCD config, jlink when it lists J-Link.
std::string default_backend(const target::Target& t);

// The executable that runs the backend: openocd, JLinkExe, avrdude, esptool, dfu-util.
std::string tool_name(const std::string& backend);

// The J-Link commander script for the request.
std::string jlink_script(const Request& req);

// The command line, ready for a shell. Empty when the target or the image
// lacks what the backend needs.
std::string command(const Request& req);

// True when the tool of the backend is found in PATH.
bool available(const std::string& backend);

// The command that resets the board without writing the flash: `resume` false
// resets and starts the program, true only resumes a halted target.
// J-Link takes its steps from a commander script (see op_script). Empty for avrdude,
// DFU and the built-in ESP32 loader.
std::string reset_command(const Request& req, bool resume);

// Operations that do not write a new image. `file` is the file read into (Read)
// or the image compared with the chip (Verify). Empty when the backend or the
// target lacks what the operation needs (for example, no flash size for a read).
enum class Op { Read, Erase, Identify, FlashId, Verify, Halt, Reset, Resume, Detach };
std::string op_command(const Request& req, Op op, const std::string& file = std::string());

// The J-Link commander script for an operation, written to the file op_command names.
// Empty for other backends.
std::string op_script(const Request& req, Op op, const std::string& file = std::string());

// avrdude fuse or lock byte: `memory` is lfuse, hfuse, efuse or lock. An empty
// value reads it; a hex value such as 0xd9 writes it. Empty for other inputs.
std::string avr_fuse_command(const Request& req, const std::string& memory, const std::string& value);

// --- Images, fuses and option bytes (the flash panel) ---

// One image written to the chip: an address, the file and a display name.
struct ImagePart {
    std::uint64_t address = 0;
    std::string file;
    std::string name;
    std::uint64_t size = 0; // bytes, 0 when the file is missing
};

// Names and sizes of the images of a flash_args list (bootloader, partition
// table, application). The name of an unknown file is its file name.
std::vector<ImagePart> image_parts(const std::vector<std::pair<std::uint64_t, std::string>>& parts);

// One entry of an ESP32 partition table.
struct Partition {
    std::string name;
    std::uint8_t type = 0;
    std::uint8_t subtype = 0;
    std::uint64_t offset = 0;
    std::uint64_t size = 0;
};

// Parses a binary ESP32 partition table (32-byte entries, ends at the MD5
// record 0xEBEB or an empty entry). Empty when the table is malformed.
std::vector<Partition> parse_partition_table(const std::vector<std::uint8_t>& table);

// Human name of an ESP32 partition type/subtype: "app/factory", "data/nvs", ...
std::string partition_kind(std::uint8_t type, std::uint8_t subtype);

// "24.5 КБ": a size for the window.
std::string size_text(std::uint64_t bytes);

// AVR fuse memories in display order: lfuse, hfuse, efuse, lock.
const std::vector<std::string>& avr_fuse_memories();

// Russian title of an AVR fuse memory ("Биты часов и запуска" for lfuse).
std::string avr_fuse_title(const std::string& memory);

// Parses the value avrdude prints for `-U lfuse:r:-:h`: the last hex number
// in the text ("0x62" or "62"). False when there is none.
bool parse_fuse_hex(const std::string& text, std::uint8_t& value);

// The known bits of an AVR fuse byte with their meaning, one per line.
// `part` is the avrdude part (m328p, t85) or the MCU name. The table covers the
// bits shared by the ATmega/ATtiny families; unknown bits stay unnamed.
std::string avr_fuse_bits(const std::string& part, const std::string& memory, std::uint8_t value);

// The STM32F1 option byte area: read with op_command(Read) after pointing the
// request at it with option_read_request.
constexpr std::uint64_t kStm32OptionAddress = 0x1FFFF800;
constexpr std::uint64_t kStm32OptionSize = 0x10;

// The request pointed at the STM32F1 option byte area, for op_command(Read).
Request option_read_request(Request req);

// Decodes the option byte area: RDP, USER (watchdog, reset in stop/standby,
// boot bank, user data) and the complement check.
std::string stm32_option_text(const std::vector<std::uint8_t>& bytes);

// OpenOCD command that writes the STM32F1 user option byte with
// `stm32f1x options_write 0 ...`. `hardware_watchdog`: HWWDG instead of SWWDG;
// `reset_standby`/`reset_stop`: reset is generated when entering those modes;
// `user`: the remaining user bits (user data). Empty without an OpenOCD config.
std::string stm32_option_write_command(const Request& req, bool hardware_watchdog,
                                       bool reset_standby, bool reset_stop, std::uint8_t user);

// Runs reset_command; the command and all output go to `log`.
int reset(const Request& req, bool resume, const job::Log& log);

// A hint in Russian for a known error line of the backend, empty when the line is not recognized.
std::string diagnose(const std::string& backend, const std::string& line);

// True for backends that talk over a serial port: avrdude, esptool and the built-in ESP32 loader.
bool needs_port(const std::string& backend);

// The serial port for a backend that needs one: `requested`, else the target's port.
// esptool and the built-in ESP32 loader also take the only USB serial port in `ports`.
// Otherwise returns false and a message in Russian in `error` (it asks to choose a port).
bool choose_port(const std::string& backend, const std::string& requested, const std::string& target_port,
                 const std::vector<std::string>& ports, std::string& port, std::string& error);

// Runs the backend. Returns its exit code; the command and all output go to `log`.
// Known errors get a hint line after them. A J-Link run that prints a connection
// or programming failure returns 1 even when J-Link exits with 0.
int run(const Request& req, const job::Log& log);

} // namespace flash
