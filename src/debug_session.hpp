#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "gdbmi.hpp"
#include "proc.hpp"

namespace debug {

enum class State { Idle, Starting, Connecting, Halted, Running, Exited, Error };

struct Frame {
    int level = 0;
    std::string func;
    std::string file;
    int line = 0;
    std::uint64_t pc = 0;
};

struct Variable {
    std::string name;
    std::string type;
    std::string value;
};

struct Register {
    std::string name;
    std::uint64_t value = 0;
    bool changed = false;
};

struct Breakpoint {
    int id = 0;
    std::string file;
    int line = 0;
    std::uint64_t addr = 0;
    std::string condition;
    bool enabled = true;
    bool hardware = false;
};

struct Memory {
    std::uint64_t addr = 0;
    std::vector<std::uint8_t> bytes;
};

// What to start: the GDB server (empty server_argv: a server is already running),
// the gdb binary and the ELF file to debug.
struct Request {
    std::string gdb;
    std::string elf;
    std::vector<std::string> server_argv;
    int gdb_port = 3333;
    std::string host = "localhost";
    std::vector<std::string> init_commands; // console commands run before connecting
    int ready_timeout_ms = 15000;
};

// The gdb binary for a toolchain prefix ("arm-none-eabi-", "xtensa-"): the installed
// one from tools/manifest.json when there is one, otherwise a PATH lookup.
std::string gdb_for_prefix(const std::string& prefix);

class Session {
public:
    using Notify = std::function<void()>;
    using Reply = std::function<void(const gdbmi::Record&)>;

    ~Session() { stop(); }

    bool start(const Request& req, std::string& error);
    void stop();
    void poll();                                    // UI thread: takes lines, parses MI, updates state
    State state() const { return state_; }
    const std::string& last_error() const { return last_error_; }
    const std::string& stop_reason() const { return stop_reason_; }

    // Commands are asynchronous: the answer comes in a later poll().
    void cont();
    void step_over();
    void step_into();
    void step_out();
    void interrupt();
    void run_to(const std::string& file, int line);
    void reset_and_halt();                          // monitor reset halt
    void select_frame(int level);
    void add_breakpoint(const std::string& file, int line, const std::string& condition = {}, bool hardware = false);
    void remove_breakpoint(int id);
    void set_breakpoint_enabled(int id, bool on);
    void read_memory(std::uint64_t addr, std::size_t count);
    void console(const std::string& command);
    void note(const std::string& line) { log(line); } // a line of the IDE in the debugger console

    const std::vector<Frame>& frames() const { return frames_; }
    const std::vector<Variable>& locals() const { return locals_; }
    const std::vector<Register>& registers() const { return registers_; }
    const std::vector<Breakpoint>& breakpoints() const { return breakpoints_; }
    const Memory& memory() const { return memory_; }
    const std::vector<std::string>& console_log() const { return console_log_; }
    const std::vector<std::string>& server_log() const { return server_log_; }
    std::optional<Frame> stop_location() const;     // the frame of the last stop, for the editor marker

    void set_notify(Notify notify) { notify_ = std::move(notify); }
    void set_command_timeout_ms(int ms) { command_timeout_ms_ = ms; }

private:
    struct Pending {
        std::string command;
        std::int64_t deadline_ms = 0;
        Reply reply;
    };

    std::uint64_t send(const std::string& command, Reply reply = {}, int timeout_ms = 0);
    void on_line(const std::string& line);
    void on_record(const gdbmi::Record& r);
    void on_stopped(const gdbmi::Record& r);
    bool start_gdb(std::string& error);
    void on_connected(const gdbmi::Record& r);
    void refresh_halted();
    void fail(const std::string& message);
    void shutdown_processes();
    void log(const std::string& line);

    Request req_;
    proc::Child server_;
    proc::Child gdb_;
    State state_ = State::Idle;
    bool server_ready_ = false;
    bool stopping_ = false;
    std::int64_t ready_deadline_ms_ = 0;
    std::uint64_t next_token_ = 1;
    int command_timeout_ms_ = 5000;
    std::map<std::uint64_t, Pending> pending_;
    std::vector<std::string> register_names_;
    std::string last_error_;
    std::string stop_reason_;
    std::optional<Frame> stop_frame_;
    std::vector<Frame> frames_;
    std::vector<Variable> locals_;
    std::vector<Register> registers_;
    std::vector<Breakpoint> breakpoints_;
    Memory memory_;
    std::vector<std::string> console_log_;
    std::vector<std::string> server_log_;
    Notify notify_;
};

} // namespace debug
