#include "debug_view.hpp"

#include <cstdio>

namespace debug {

namespace {

constexpr std::size_t kSnapshotLines = 400;

bool ends_with(const std::string& s, const std::string& tail) {
    return s.size() >= tail.size() && s.compare(s.size() - tail.size(), tail.size(), tail) == 0;
}

} // namespace

Snapshot snapshot(const Session& s) {
    Snapshot out;
    out.state = s.state();
    out.reason = s.stop_reason();
    out.error = s.last_error();
    out.frames = s.frames();
    out.locals = s.locals();
    out.breakpoints = s.breakpoints();
    const std::vector<std::string>& log = s.console_log();
    const std::size_t from = log.size() > kSnapshotLines ? log.size() - kSnapshotLines : 0;
    out.console.assign(log.begin() + static_cast<std::ptrdiff_t>(from), log.end());
    return out;
}

Action key_action(Key key, bool shift, State state) {
    switch (key) {
        case Key::F5:
            if (shift) return state == State::Idle ? Action::None : Action::Stop;
            if (state == State::Idle || state == State::Exited || state == State::Error) return Action::Start;
            if (state == State::Halted) return Action::Continue;
            return Action::None;
        case Key::F6:
            return !shift && state == State::Running ? Action::Pause : Action::None;
        case Key::F9:
            return Action::ToggleBreakpoint;
        case Key::F10:
            return !shift && state == State::Halted ? Action::StepOver : Action::None;
        case Key::F11:
            if (state != State::Halted) return Action::None;
            return shift ? Action::StepOut : Action::StepInto;
    }
    return Action::None;
}

std::string reason_title(const std::string& reason) {
    if (reason == "breakpoint-hit") return "точка останова";
    if (reason == "end-stepping-range") return "шаг выполнен";
    if (reason == "function-finished") return "выход из функции";
    if (reason == "location-reached") return "достигнута строка";
    if (reason == "signal-received") return "пауза или сигнал";
    if (reason == "exited-normally") return "программа завершилась";
    return reason;
}

std::string state_title(State state, const std::string& reason) {
    switch (state) {
        case State::Idle:
        case State::Error:
            return "Сервер отладки не запущен: проверьте программатор";
        case State::Starting:
            return "Запуск сервера отладки...";
        case State::Connecting:
            return "Подключение к серверу отладки...";
        case State::Halted:
            return reason.empty() ? std::string("Остановлено") : "Остановлено: " + reason_title(reason);
        case State::Running:
            return "Программа выполняется";
        case State::Exited:
            return "Программа завершилась";
    }
    return {};
}

std::string frame_text(const Frame& f) {
    char addr[32];
    std::snprintf(addr, sizeof addr, "0x%08llx", static_cast<unsigned long long>(f.pc));
    const std::string where = f.file.empty() ? std::string(addr) : f.file + ":" + std::to_string(f.line);
    return "#" + std::to_string(f.level) + "  " + (f.func.empty() ? std::string("??") : f.func) + "  " + where;
}

std::string variable_text(const Variable& v) {
    return v.name + (v.type.empty() ? std::string() : " (" + v.type + ")") + " = " + v.value;
}

bool same_file(const std::string& path, const std::string& reported) {
    if (reported.empty() || path.empty()) return false;
    std::string name = reported;
    if (name.rfind("./", 0) == 0) name.erase(0, 2);
    return path == name || ends_with(path, "/" + name);
}

std::string file_base(const std::string& path) {
    const std::size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string spot_text(const Spot& s) {
    return file_base(s.file) + ":" + std::to_string(s.line);
}

std::string spot_status(const Spot& s, bool connected_now, bool installed) {
    if (!connected_now) return {};
    if (installed) return "установлена";
    return s.sent ? std::string("не установлена") : std::string("ожидает");
}

int find_spot(const std::vector<Spot>& spots, const std::string& file, int line) {
    for (std::size_t i = 0; i < spots.size(); ++i) {
        if (spots[i].file == file && spots[i].line == line) return static_cast<int>(i);
    }
    return -1;
}

const Breakpoint* breakpoint_for(const std::vector<Breakpoint>& bps, const Spot& s) {
    for (const Breakpoint& b : bps) {
        if (b.line == s.line && same_file(s.file, b.file)) return &b;
    }
    return nullptr;
}

std::vector<Step> plan_sync(const std::vector<Spot>& spots, const std::vector<Breakpoint>& bps, std::uint64_t now_ms) {
    std::vector<Step> steps;
    for (std::size_t i = 0; i < spots.size(); ++i) {
        const Spot& s = spots[i];
        const Breakpoint* b = breakpoint_for(bps, s);
        if (!b) {
            if (!s.sent) steps.push_back(Step{Step::Kind::Add, i, 0});
            continue;
        }
        if (s.busy_until_ms > now_ms || b->enabled == s.enabled) continue;
        steps.push_back(Step{s.enabled ? Step::Kind::Enable : Step::Kind::Disable, i, b->id});
    }
    return steps;
}

bool is_error_line(const std::string& line) {
    return line.rfind("ошибка", 0) == 0;
}

} // namespace debug
