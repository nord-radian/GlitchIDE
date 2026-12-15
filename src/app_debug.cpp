#include <algorithm>
#include <filesystem>

#include "app.hpp"
#include "target.hpp"

namespace fs = std::filesystem;

namespace ide {

namespace {

constexpr std::uint64_t kBusyMs = 1000; // gdb answers a breakpoint change within this time
constexpr int kOpenocdGdbPort = 3333;
constexpr int kTelnetPort = 4444;
constexpr int kTclPort = 6666;
constexpr int kJlinkGdbPort = 2331;

bool is_regular(const std::string& path) {
    std::error_code ec;
    return fs::is_regular_file(fs::u8path(path), ec);
}

std::string join_argv(const std::vector<std::string>& argv) {
    std::string out;
    for (const std::string& arg : argv) out += (out.empty() ? "" : " ") + arg;
    return out;
}

bool debug_key_code(SDL_Keycode key, debug::Key& out) {
    switch (key) {
        case SDLK_F5: out = debug::Key::F5; return true;
        case SDLK_F6: out = debug::Key::F6; return true;
        case SDLK_F9: out = debug::Key::F9; return true;
        case SDLK_F10: out = debug::Key::F10; return true;
        case SDLK_F11: out = debug::Key::F11; return true;
        default: return false;
    }
}

} // namespace

void App::debug_command(debug::Key key, bool shift) {
    debug_action(debug::key_action(key, shift, debug_.state()));
}

void App::toggle_debug_panel() {
    debug_open_ = !debug_open_;
}

bool App::debug_key_event(const SDL_Event& e) {
    if (e.type != SDL_EVENT_KEY_DOWN) return false;
    const SDL_Keymod mod = static_cast<SDL_Keymod>(e.key.mod);
    debug::Key key{};
    if (debug_key_code(e.key.key, key) && (mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT)) == 0) {
        debug_command(key, (mod & SDL_KMOD_SHIFT) != 0);
        return true;
    }
    return debug_panel_.console_focused() && debug_panel_.key(e.key.key, mod);
}

void App::debug_action(debug::Action action) {
    switch (action) {
        case debug::Action::None: break;
        case debug::Action::Start: debug_start(); break;
        case debug::Action::Continue: debug_.cont(); break;
        case debug::Action::Pause: debug_.interrupt(); break;
        case debug::Action::Stop: debug_stop(); break;
        case debug::Action::ToggleBreakpoint: debug_toggle_breakpoint(); break;
        case debug::Action::StepOver: debug_.step_over(); break;
        case debug::Action::StepInto: debug_.step_into(); break;
        case debug::Action::StepOut: debug_.step_out(); break;
    }
}

void App::debug_start() {
    debug_open_ = true;
    if (!has_project()) {
        debug_.note("Откройте проект: для отладки нужна собранная прошивка");
        return;
    }
    target::Target t;
    if (!load_project_target(t)) return;
    const std::string base = t.engine == "esp-idf" ? project_name_ : t.id;
    const std::string elf = project_dir_ + "/build/" + project_target_ + "/" + base + ".elf";
    if (!is_regular(elf)) {
        debug_.note("Нет прошивки " + elf + ": соберите проект (Ctrl+B) и прошейте плату");
        return;
    }

    debug::Request req;
    req.gdb = debug::gdb_for_prefix(t.prefix);
    req.elf = elf;
    req.gdb_port = kOpenocdGdbPort;
    req.server_argv = target::openocd_server_argv(t, kOpenocdGdbPort, kTelnetPort, kTclPort);
    if (req.server_argv.empty()) {
        req.server_argv = target::jlink_server_argv(t, kJlinkGdbPort);
        if (!req.server_argv.empty()) req.gdb_port = kJlinkGdbPort;
    }
    debug_hw_ = t.prefix.rfind("avr-", 0) != 0; // AVR has no hardware breakpoints in this path
    for (debug::Spot& s : spots_) {
        s.sent = false;
        s.busy_until_ms = 0;
    }
    debug_stop_key_.clear();
    debug_stop_path_.clear();
    debug_stop_line_ = 0;
    debug_panel_.set_selected_frame(0);

    std::string error;
    if (!debug_.start(req, error)) {
        debug_.note("ошибка: " + error);
        return;
    }
    debug_.note(req.server_argv.empty()
                    ? "Сервер для цели не описан, подключение к localhost:" + std::to_string(req.gdb_port)
                    : "Сервер: " + join_argv(req.server_argv));
}

void App::debug_stop() {
    debug_.stop();
    debug_stop_key_.clear();
    debug_stop_path_.clear();
    debug_stop_line_ = 0;
    debug_panel_.set_selected_frame(0);
}

void App::debug_toggle_breakpoint() {
    const std::string path = file_path();
    if (path.empty()) {
        add_line("Точка останова: откройте и сохраните файл", Kind::Warn);
        return;
    }
    const int line = current_editor().buf.caret().line + 1;
    const int index = debug::find_spot(spots_, path, line);
    if (index >= 0) {
        debug_remove_spot(static_cast<std::size_t>(index));
        return;
    }
    debug::Spot s;
    s.file = path;
    s.line = line;
    spots_.push_back(s);
}

void App::debug_remove_spot(std::size_t index) {
    if (index >= spots_.size()) return;
    const debug::State st = debug_.state();
    if (st == debug::State::Halted || st == debug::State::Running) {
        const debug::Breakpoint* b = debug::breakpoint_for(debug_.breakpoints(), spots_[index]);
        if (b) debug_.remove_breakpoint(b->id);
    }
    spots_.erase(spots_.begin() + static_cast<std::ptrdiff_t>(index));
}

void App::debug_frame() {
    debug_.poll();
    if (debug_fixture_) return;

    const debug::State st = debug_.state();
    if (st == debug::State::Halted || st == debug::State::Running) debug_sync();

    const std::optional<debug::Frame> loc = debug_.stop_location();
    std::string key;
    if (loc) key = std::to_string(loc->pc) + " " + loc->file + ":" + std::to_string(loc->line);
    if (key == debug_stop_key_) return;
    debug_stop_key_ = key;
    debug_panel_.set_selected_frame(0);
    if (loc) {
        debug_show_frame(*loc);
    } else {
        debug_stop_path_.clear();
        debug_stop_line_ = 0;
    }
}

void App::debug_sync() {
    const std::uint64_t now = SDL_GetTicks();
    for (const debug::Step& step : debug::plan_sync(spots_, debug_.breakpoints(), now)) {
        debug::Spot& s = spots_[step.spot];
        switch (step.kind) {
            case debug::Step::Kind::Add:
                debug_.add_breakpoint(s.file, s.line, {}, debug_hw_);
                s.sent = true;
                break;
            case debug::Step::Kind::Enable:
                debug_.set_breakpoint_enabled(step.gdb_id, true);
                s.busy_until_ms = now + kBusyMs;
                break;
            case debug::Step::Kind::Disable:
                debug_.set_breakpoint_enabled(step.gdb_id, false);
                s.busy_until_ms = now + kBusyMs;
                break;
        }
    }
}

void App::debug_show_frame(const debug::Frame& f) {
    const std::string path = debug_source(f.file);
    debug_stop_path_ = path;
    debug_stop_line_ = path.empty() ? 0 : f.line;
    if (!path.empty() && f.line > 0) open_file(path, f.line);
}

std::string App::debug_source(const std::string& file) const {
    if (file.empty()) return {};
    if (fs::u8path(file).is_absolute() && is_regular(file)) return file;
    for (const Tab& tab : tabs_) {
        if (debug::same_file(tab.path, file)) return tab.path;
    }
    if (!has_project()) return {};
    const std::string base = debug::file_base(file);
    std::error_code ec;
    for (fs::recursive_directory_iterator it(fs::u8path(project_dir_), ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path p = it->path();
        if (p.filename().u8string() == "build" && it->is_directory(ec)) {
            it.disable_recursion_pending();
            continue;
        }
        if (p.filename().u8string() == base && it->is_regular_file(ec) && debug::same_file(p.u8string(), file)) {
            return p.u8string();
        }
    }
    return {};
}

void App::debug_apply_marks() {
    if (!editor_active()) return;
    const std::string path = file_path();
    std::vector<code::BreakMark> marks;
    for (const debug::Spot& s : spots_) {
        if (s.file == path) marks.push_back(code::BreakMark{s.line, s.enabled});
    }
    const bool stopped_here = !path.empty() && path == debug_stop_path_;
    current_editor().set_debug_marks(stopped_here ? debug_stop_line_ : 0, std::move(marks));
}

void App::draw_debug() {
    const debug::Snapshot snap = debug_fixture_ ? *debug_fixture_ : debug::snapshot(debug_);
    debug_panel_.draw(ui_, fonts_, layout_.debug, snap, spots_);
    for (const debug::Panel::Request& r : debug_panel_.take_requests()) {
        const std::size_t index = r.index >= 0 ? static_cast<std::size_t>(r.index) : spots_.size();
        switch (r.kind) {
            case debug::Panel::Request::Kind::Run:
                debug_action(r.action);
                break;
            case debug::Panel::Request::Kind::SelectFrame:
                debug_panel_.set_selected_frame(r.index);
                if (debug_.state() == debug::State::Halted && !debug_fixture_) debug_.select_frame(r.index);
                for (const debug::Frame& f : snap.frames) {
                    if (f.level == r.index) debug_show_frame(f);
                }
                break;
            case debug::Panel::Request::Kind::OpenSpot:
                if (index < spots_.size()) open_file(spots_[index].file, spots_[index].line);
                break;
            case debug::Panel::Request::Kind::ToggleSpot:
                if (index < spots_.size()) spots_[index].enabled = !spots_[index].enabled;
                break;
            case debug::Panel::Request::Kind::DeleteSpot:
                debug_remove_spot(index);
                break;
            case debug::Panel::Request::Kind::Command: {
                const debug::State st = debug_.state();
                if (st == debug::State::Halted || st == debug::State::Running) {
                    debug_.console(r.text);
                } else {
                    debug_.note("сервер отладки не подключён, команда не отправлена: " + r.text);
                }
                break;
            }
        }
    }
}

void App::set_debug_fixture(const debug::Snapshot& snap) {
    debug_fixture_ = snap;
    debug_open_ = true;
    debug_panel_.set_selected_frame(snap.frames.empty() ? 0 : snap.frames.front().level);
    if (!snap.frames.empty()) debug_show_frame(snap.frames.front());
}

} // namespace ide
