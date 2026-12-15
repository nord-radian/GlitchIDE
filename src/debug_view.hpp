#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "debug_session.hpp"

// What the debugger panel and the editor show. No SDL: the rules are tested in core-test.
namespace debug {

// A breakpoint asked for in the IDE. The IDE keeps the list, gdb gets it when the session is connected.
struct Spot {
    std::string file;                // absolute path of the source file
    int line = 0;                    // 1-based
    bool enabled = true;
    bool sent = false;               // -break-insert was sent in the current session
    std::uint64_t busy_until_ms = 0; // gdb is answering a change for this spot
};

// A copy of what the session holds, so the panel can also be drawn from fixture data.
struct Snapshot {
    State state = State::Idle;
    std::string reason;
    std::string error;
    std::vector<Frame> frames;
    std::vector<Variable> locals;
    std::vector<Breakpoint> breakpoints;
    std::vector<std::string> console;
};

Snapshot snapshot(const Session& s);

enum class Key { F5, F6, F9, F10, F11 };
enum class Action { None, Start, Continue, Pause, Stop, ToggleBreakpoint, StepOver, StepInto, StepOut };

// What a key does in this state. Shift+F5 stops, Shift+F11 steps out, F9 always toggles a breakpoint.
Action key_action(Key key, bool shift, State state);

std::string state_title(State state, const std::string& reason);
std::string reason_title(const std::string& reason);
std::string frame_text(const Frame& f);
std::string variable_text(const Variable& v);

// True when the path of a source file and the file name gdb reports are the same file.
bool same_file(const std::string& path, const std::string& reported);
std::string file_base(const std::string& path);
std::string spot_text(const Spot& s);
std::string spot_status(const Spot& s, bool connected, bool installed);
int find_spot(const std::vector<Spot>& spots, const std::string& file, int line);
const Breakpoint* breakpoint_for(const std::vector<Breakpoint>& bps, const Spot& s);

// A change to send to gdb so that its breakpoints match the IDE's list.
struct Step {
    enum class Kind { Add, Enable, Disable };
    Kind kind = Kind::Add;
    std::size_t spot = 0;
    int gdb_id = 0;
};
// Breakpoints not yet sent are added; a changed enabled flag is sent once gdb answers for it.
std::vector<Step> plan_sync(const std::vector<Spot>& spots, const std::vector<Breakpoint>& bps, std::uint64_t now_ms);

// Lines of the debugger console that report an error.
bool is_error_line(const std::string& line);

} // namespace debug
