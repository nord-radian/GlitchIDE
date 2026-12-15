#include "debug_session.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <system_error>
#include <thread>

#include "target.hpp"
#include "tools.hpp"

namespace fs = std::filesystem;

namespace debug {

namespace {

constexpr std::size_t kMaxLog = 2000;
constexpr int kConnectTimeoutMs = 10000;

std::int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::uint64_t to_u64(const std::string& s) {
    return std::strtoull(s.c_str(), nullptr, 0);
}

int to_int(const std::string& s) {
    return static_cast<int>(std::strtol(s.c_str(), nullptr, 10));
}

std::string find_in_path(const std::string& name) {
    const char* env = std::getenv("PATH");
    if (!env) return {};
    const char sep =
#ifdef _WIN32
        ';';
#else
        ':';
#endif
    std::string dirs = env;
    std::size_t start = 0;
    while (start <= dirs.size()) {
        std::size_t end = dirs.find(sep, start);
        if (end == std::string::npos) end = dirs.size();
        const std::string dir = dirs.substr(start, end - start);
        if (!dir.empty()) {
            std::error_code ec;
            const fs::path candidate = fs::u8path(dir) / fs::u8path(name);
            if (fs::is_regular_file(candidate, ec)) return candidate.u8string();
        }
        start = end + 1;
    }
    return {};
}

Frame frame_of(const gdbmi::Value& v) {
    Frame f;
    f.level = to_int(v.str("level"));
    f.func = v.str("func");
    f.file = v.str("file");
    f.line = to_int(v.str("line"));
    f.pc = to_u64(v.str("addr"));
    return f;
}

Breakpoint breakpoint_of(const gdbmi::Value& v) {
    Breakpoint b;
    b.id = to_int(v.str("number"));
    b.file = v.str("file");
    b.line = to_int(v.str("line"));
    b.addr = to_u64(v.str("addr"));
    b.condition = v.str("cond");
    b.enabled = v.str("enabled") == "y";
    b.hardware = v.str("type") == "hw breakpoint";
    return b;
}

void trim_log(std::vector<std::string>& lines) {
    if (lines.size() > kMaxLog) lines.erase(lines.begin(), lines.begin() + static_cast<std::ptrdiff_t>(lines.size() - kMaxLog));
}

} // namespace

std::string gdb_for_prefix(const std::string& prefix) {
    std::vector<std::string> names;
    if (prefix.rfind("xtensa-", 0) == 0) {
        const std::string own = tools::find("xtensa-gdb");
        if (!own.empty()) return own;
        names = {"xtensa-esp32-elf-gdb"};
    } else if (prefix.rfind("avr-", 0) == 0) {
        names = {"avr-gdb"};
    } else {
        const std::string gcc = tools::find("arm-none-eabi-gcc");
        if (!gcc.empty()) {
            const fs::path gdb = fs::u8path(gcc).parent_path() / fs::u8path("arm-none-eabi-gdb");
            std::error_code ec;
            if (fs::is_regular_file(gdb, ec)) return gdb.u8string();
        }
        names = {"arm-none-eabi-gdb", "gdb-multiarch", "gdb"};
    }
    for (const std::string& name : names) {
        const std::string found = find_in_path(name);
        if (!found.empty()) return found;
    }
    return names.front();
}

bool Session::start(const Request& req, std::string& error) {
    if (state_ != State::Idle && state_ != State::Exited && state_ != State::Error) {
        error = "сессия отладки уже запущена";
        return false;
    }
    stop();
    req_ = req;
    last_error_.clear();
    stop_reason_.clear();
    stop_frame_.reset();
    frames_.clear();
    locals_.clear();
    registers_.clear();
    register_names_.clear();
    breakpoints_.clear();
    memory_ = Memory{};
    console_log_.clear();
    server_log_.clear();
    server_ready_ = false;
    stopping_ = false;

    if (!req.server_argv.empty()) {
        if (!server_.start(req.server_argv)) {
            error = server_.error();
            return false;
        }
        state_ = State::Starting;
        ready_deadline_ms_ = now_ms() + req.ready_timeout_ms;
    } else {
        if (!start_gdb(error)) return false;
    }
    return true;
}

bool Session::start_gdb(std::string& error) {
    if (!gdb_.start({req_.gdb, "--interpreter=mi3", "-nx", "-q", req_.elf})) {
        error = "не удалось запустить " + req_.gdb + ": " + gdb_.error();
        return false;
    }
    state_ = State::Connecting;
    // -exec-interrupt only works on an asynchronous target.
    send("-gdb-set target-async on");
    for (const std::string& cmd : req_.init_commands) send("-interpreter-exec console " + gdbmi::quote(cmd));
    send("-target-select remote " + req_.host + ":" + std::to_string(req_.gdb_port),
         [this](const gdbmi::Record& r) { on_connected(r); }, kConnectTimeoutMs);
    return true;
}

void Session::stop() {
    if (!gdb_.running() && !server_.running() && state_ == State::Idle) return;
    stopping_ = true;
    if (gdb_.running() && state_ == State::Running) {
        // gdb refuses -gdb-exit while the target runs, so halt it first.
        send("-exec-interrupt");
        for (int waited = 0; waited < 1000 && state_ == State::Running; waited += 20) {
            for (const std::string& line : gdb_.take_lines()) on_line(line);
            if (state_ == State::Running) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
    if (gdb_.running()) {
        send("-gdb-exit");
        for (int waited = 0; waited < 1500 && gdb_.running(); waited += 20) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
    shutdown_processes();
    state_ = State::Idle;
    stopping_ = false;
    stop_frame_.reset();
}

void Session::shutdown_processes() {
    pending_.clear();
    server_.stop();
    gdb_.stop();
}

void Session::fail(const std::string& message) {
    last_error_ = message;
    log("ошибка: " + message);
    state_ = State::Error;
    shutdown_processes();
}

void Session::log(const std::string& line) {
    console_log_.push_back(line);
    trim_log(console_log_);
}

void Session::poll() {
    if (state_ == State::Idle) return;
    bool progress = false;

    if (!req_.server_argv.empty()) {
        for (const std::string& line : server_.take_lines()) {
            progress = true;
            server_log_.push_back(line);
            trim_log(server_log_);
            if (state_ == State::Starting && !server_ready_ && target::server_ready_line(line, req_.gdb_port)) {
                server_ready_ = true;
            } else if (state_ == State::Starting && target::server_failure_line(line)) {
                fail("сервер отладки: " + line);
                break;
            }
        }
        if (state_ == State::Starting) {
            if (server_ready_) {
                std::string error;
                if (!start_gdb(error)) fail(error);
            } else if (state_ == State::Starting && !server_.running()) {
                fail("сервер отладки завершился до готовности");
            } else if (state_ == State::Starting && now_ms() > ready_deadline_ms_) {
                fail("сервер отладки не сообщил о готовности за " + std::to_string(req_.ready_timeout_ms / 1000) + " с");
            }
        }
    }

    if (state_ == State::Idle || state_ == State::Error) {
        if (progress && notify_) notify_();
        return;
    }

    for (const std::string& line : gdb_.take_lines()) {
        progress = true;
        on_line(line);
        if (state_ == State::Error) break;
    }

    if (state_ != State::Error && state_ != State::Starting && !stopping_) {
        if (!gdb_.running()) {
            fail("gdb завершился" + (gdb_.exit_code() >= 0 ? " с кодом " + std::to_string(gdb_.exit_code()) : std::string()));
        } else if (!req_.server_argv.empty() && !server_.running()) {
            fail("сервер отладки завершился");
        }
    }

    if (state_ != State::Error) {
        const std::int64_t now = now_ms();
        std::vector<std::pair<std::uint64_t, Pending>> expired;
        for (auto it = pending_.begin(); it != pending_.end();) {
            if (it->second.deadline_ms <= now) {
                expired.emplace_back(it->first, std::move(it->second));
                it = pending_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto& e : expired) {
            progress = true;
            log("нет ответа gdb на команду: " + e.second.command);
            if (e.second.reply) {
                gdbmi::Record r;
                r.kind = gdbmi::Record::Kind::Result;
                r.token = e.first;
                r.cls = "timeout";
                e.second.reply(r);
            }
            if (state_ == State::Error) break;
        }
    }

    if (progress && notify_) notify_();
}

std::uint64_t Session::send(const std::string& command, Reply reply, int timeout_ms) {
    if (!gdb_.running()) return 0;
    const std::uint64_t token = next_token_++;
    if (!gdb_.write_line(gdbmi::format(token, command))) {
        log("gdb не принял команду: " + command);
        return 0;
    }
    Pending p;
    p.command = command;
    p.deadline_ms = now_ms() + (timeout_ms > 0 ? timeout_ms : command_timeout_ms_);
    p.reply = std::move(reply);
    pending_[token] = std::move(p);
    return token;
}

void Session::on_line(const std::string& line) {
    on_record(gdbmi::parse(line));
}

void Session::on_record(const gdbmi::Record& r) {
    using K = gdbmi::Record::Kind;
    switch (r.kind) {
    case K::Result: {
        if (r.cls == "running") {
            state_ = State::Running;
            stop_reason_.clear();
        }
        Reply reply;
        auto it = pending_.find(r.token);
        if (it != pending_.end()) {
            reply = std::move(it->second.reply);
            pending_.erase(it);
        }
        if (r.cls == "error") {
            last_error_ = r.data.str("msg");
            log("ошибка: " + last_error_);
        }
        if (reply) reply(r);
        break;
    }
    case K::Exec:
        if (r.cls == "stopped") on_stopped(r);
        else if (r.cls == "running") {
            state_ = State::Running;
            stop_reason_.clear();
        }
        break;
    case K::Console:
    case K::Target:
    case K::Log:
    case K::Unknown: {
        std::string text = r.text;
        std::size_t start = 0;
        while (true) {
            const std::size_t nl = text.find('\n', start);
            log(text.substr(start, nl == std::string::npos ? std::string::npos : nl - start));
            if (nl == std::string::npos) break;
            start = nl + 1;
        }
        break;
    }
    case K::Status:
    case K::Notify:
    case K::Prompt:
        break;
    }
}

void Session::on_connected(const gdbmi::Record& r) {
    if (r.cls == "error" || r.cls == "timeout") {
        const std::string why = r.cls == "timeout" ? std::string("нет ответа") : r.data.str("msg");
        fail("не удалось подключиться к серверу: " + why);
        return;
    }
    if (r.cls != "done" && r.cls != "connected") return;
    state_ = State::Halted;
    refresh_halted();
}

void Session::on_stopped(const gdbmi::Record& r) {
    stop_reason_ = r.data.str("reason");
    if (stop_reason_.rfind("exited", 0) == 0) {
        state_ = State::Exited;
        stop_frame_.reset();
        frames_.clear();
        locals_.clear();
        return;
    }
    state_ = State::Halted;
    stop_frame_.reset();
    if (const gdbmi::Value* f = r.data.find("frame")) stop_frame_ = frame_of(*f);
    refresh_halted();
}

void Session::refresh_halted() {
    if (register_names_.empty()) {
        send("-data-list-register-names", [this](const gdbmi::Record& names) {
            if (names.cls != "done") return;
            register_names_.clear();
            if (const gdbmi::Value* list = names.data.find("register-names")) {
                for (const auto& f : list->fields) register_names_.push_back(f.second.text);
            }
        });
    }
    send("-stack-list-frames", [this](const gdbmi::Record& r) {
        if (r.cls != "done") return;
        frames_.clear();
        if (const gdbmi::Value* stack = r.data.find("stack")) {
            for (const auto& f : stack->fields) {
                if (f.second.kind == gdbmi::Value::Kind::Tuple) frames_.push_back(frame_of(f.second));
            }
        }
    });
    send("-stack-list-locals --all-values", [this](const gdbmi::Record& r) {
        if (r.cls != "done") return;
        locals_.clear();
        if (const gdbmi::Value* list = r.data.find("locals")) {
            for (const auto& f : list->fields) {
                Variable v;
                v.name = f.second.str("name");
                v.type = f.second.str("type");
                v.value = f.second.str("value");
                locals_.push_back(std::move(v));
            }
        }
    });
    send("-data-list-register-values x", [this](const gdbmi::Record& r) {
        if (r.cls != "done") return;
        std::vector<Register> old = std::move(registers_);
        registers_.clear();
        if (const gdbmi::Value* list = r.data.find("register-values")) {
            for (const auto& f : list->fields) {
                const std::size_t index = static_cast<std::size_t>(to_int(f.second.str("number")));
                Register reg;
                reg.name = index < register_names_.size() ? register_names_[index] : "r" + std::to_string(index);
                reg.value = to_u64(f.second.str("value"));
                for (const Register& prev : old) {
                    if (prev.name == reg.name) reg.changed = prev.value != reg.value;
                }
                registers_.push_back(std::move(reg));
            }
        }
    });
}

std::optional<Frame> Session::stop_location() const {
    return state_ == State::Halted ? stop_frame_ : std::nullopt;
}

void Session::cont() {
    send("-exec-continue");
}

void Session::step_over() {
    send("-exec-next");
}

void Session::step_into() {
    send("-exec-step");
}

void Session::step_out() {
    send("-exec-finish");
}

void Session::interrupt() {
    send("-exec-interrupt");
}

void Session::run_to(const std::string& file, int line) {
    send("-exec-until " + gdbmi::quote(file + ":" + std::to_string(line)));
}

void Session::reset_and_halt() {
    console("monitor reset halt");
}

void Session::select_frame(int level) {
    send("-stack-select-frame " + std::to_string(level), [this](const gdbmi::Record& r) {
        if (r.cls == "done") refresh_halted();
    });
}

void Session::add_breakpoint(const std::string& file, int line, const std::string& condition, bool hardware) {
    std::string cmd = "-break-insert ";
    if (hardware) cmd += "-h ";
    if (!condition.empty()) cmd += "-c " + gdbmi::quote(condition) + " ";
    cmd += gdbmi::quote(file + ":" + std::to_string(line));
    send(cmd, [this](const gdbmi::Record& r) {
        if (r.cls != "done") return;
        const gdbmi::Value* b = r.data.find("bkpt");
        if (!b) return;
        const Breakpoint bp = breakpoint_of(*b);
        for (Breakpoint& old : breakpoints_) {
            if (old.id == bp.id) {
                old = bp;
                return;
            }
        }
        breakpoints_.push_back(bp);
    });
}

void Session::remove_breakpoint(int id) {
    send("-break-delete " + std::to_string(id), [this, id](const gdbmi::Record& r) {
        if (r.cls != "done") return;
        for (auto it = breakpoints_.begin(); it != breakpoints_.end(); ++it) {
            if (it->id == id) {
                breakpoints_.erase(it);
                return;
            }
        }
    });
}

void Session::set_breakpoint_enabled(int id, bool on) {
    send(std::string(on ? "-break-enable " : "-break-disable ") + std::to_string(id), [this, id, on](const gdbmi::Record& r) {
        if (r.cls != "done") return;
        for (Breakpoint& b : breakpoints_) {
            if (b.id == id) b.enabled = on;
        }
    });
}

void Session::read_memory(std::uint64_t addr, std::size_t count) {
    send("-data-read-memory-bytes " + std::to_string(addr) + " " + std::to_string(count), [this](const gdbmi::Record& r) {
        if (r.cls != "done") return;
        const gdbmi::Value* mem = r.data.find("memory");
        if (!mem || mem->fields.empty()) return;
        const gdbmi::Value& first = mem->fields.front().second;
        memory_.addr = to_u64(first.str("begin"));
        memory_.bytes = gdbmi::hex_bytes(first.str("contents"));
    });
}

void Session::console(const std::string& command) {
    send("-interpreter-exec console " + gdbmi::quote(command));
}

} // namespace debug
