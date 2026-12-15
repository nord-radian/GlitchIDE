#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

// GDB/MI output parser (gdb --interpreter=mi3). No SDL, no I/O.
namespace gdbmi {

// A MI value: c-string, tuple {name=value,...} or list [value,...] / [name=value,...].
struct Value {
    enum class Kind { String, Tuple, List };
    Kind kind = Kind::String;
    std::string text;                                  // String
    std::vector<std::pair<std::string, Value>> fields; // Tuple and List; list items have an empty name

    const Value* find(const std::string& key) const;   // first field with this name, null if none
    std::string str(const std::string& key) const;     // text of a string field, empty if none
};

struct Record {
    enum class Kind { Result, Exec, Status, Notify, Console, Target, Log, Prompt, Unknown };
    Kind kind = Kind::Unknown;
    std::uint64_t token = 0;   // from the command this answers; 0 when the record has none
    std::string cls;           // "done", "error", "running", "stopped", "breakpoint-modified"...
    Value data;                // tuple of the fields after the class (Tuple kind)
    std::string text;          // Console, Target, Log: decoded string; Unknown: the raw line
};

// Parses one line of MI output. Unknown when the line is not MI.
Record parse(const std::string& line);

// Command line for gdb: the token followed by the MI command, e.g. format(7, "-exec-next") == "7-exec-next".
std::string format(std::uint64_t token, const std::string& command);

// A c-string for an MI argument: quoted, with \\, \" and control characters escaped.
std::string quote(const std::string& text);

// Bytes of a hex string as printed by gdb (`contents="0102ff"`).
std::vector<std::uint8_t> hex_bytes(const std::string& hex);

} // namespace gdbmi
