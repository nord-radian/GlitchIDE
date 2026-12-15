// Linux integration test. The first instance exits without destructors. The next
// instance must recover the draft and preserve the independently changed file.
#include "app.hpp"

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;
namespace {
void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    check(bool(in), "cannot open test file");
    return {std::istreambuf_iterator<char>(in), {}};
}

void quit(ide::App& app) {
    SDL_Event event{};
    event.type = SDL_EVENT_QUIT;
    app.dispatch(event);
}

void first_run(const ide::Options& opts) {
    const auto file = opts.open + "/src/main.c";
    const auto second = opts.open + "/src/second.c";
    ide::App app(opts);
    check(app.init() && app.has_project(), "first startup");
    std::string destination;
    app.dialogs().ask_save_changes = [](const auto&) { return 0; };
    app.dialogs().ask_yes_no = [](const auto&) { return false; };
    app.dialogs().save_file_as = [&](const auto&) { return destination; };

    check(app.tab_count() == 1 && app.file_path() == file, "main file initially active");
    check(app.open_file(opts.open + "/src/../src/main.c") && app.tab_count() == 1, "duplicate alias");
    check(app.open_file(second) && app.tab_count() == 2, "second file");
    app.activate_tab(0);
    destination = second;
    check(!app.save_file_as() && app.file_path() == file && read_file(second) == "other",
          "Save As over another tab");
    destination = opts.open + "/missing/new.c";
    check(!app.save_file_as() && app.file_path() == file, "failed Save As changed the path");

    auto& buffer = app.editor().buf;
    const auto original = read_file(file);
    check(buffer.file_text() == original, "lost CRLF");
    buffer.insert("123456789012345");

    // Force a real short write even as root. The limit affects this child only.
    check(std::signal(SIGXFSZ, SIG_IGN) != SIG_ERR, "ignore SIGXFSZ");
    rlimit previous{};
    check(getrlimit(RLIMIT_FSIZE, &previous) == 0, "read file size limit");
    auto limit = previous;
    limit.rlim_cur = 3;
    check(setrlimit(RLIMIT_FSIZE, &limit) == 0, "set file size limit");
    const bool saved = app.save_file();
    check(setrlimit(RLIMIT_FSIZE, &previous) == 0, "restore file size limit");
    check(!saved && buffer.modified() && read_file(file) == original, "short write corrupted original");
    check(app.save_file() && !buffer.modified() && read_file(file) == "123456789012345" + original,
          "retry after short write");

    buffer.insert("new");
    std::ofstream(file) << "external";
    app.build();
    bool conflict = false;
    for (const auto& line : app.console_text())
        if (line.find("изменён или удалён извне") != std::string::npos) conflict = true;
    check(conflict && !app.busy() && buffer.modified() && read_file(file) == "external",
          "build must stop on external conflict");
    check(!app.close_tab(0) && app.tab_count() == 2, "cancel dirty tab close");
    check(app.close_tab(1) && app.tab_count() == 1, "close unmodified tab");

    buffer.load("draft\r\n");
    buffer.mark_modified();
    // The first frame checkpoints immediately. Allow for a future startup frame.
    const auto until = SDL_GetTicks() + 3000;
    do {
        app.frame();
        const auto dir = fs::u8path(opts.data_dir) / "recovery";
        if (fs::exists(dir) && !fs::is_empty(dir)) break;
        SDL_Delay(20);
    } while (SDL_GetTicks() < until);
    quit(app);
    check(!app.quit_requested(), "quit cancelled before crash");
    std::_Exit(0);
}

void after_crash(const ide::Options& opts) {
    ide::App app(opts);
    check(app.init() && app.has_project(), "restart");
    int answer = 0;
    const auto copy = opts.open + "/src/recovered.c";
    app.dialogs().ask_save_changes = [&](const auto&) { return answer; };
    app.dialogs().save_file_as = [&](const auto&) { return copy; };

    check(app.tab_count() == 2 && app.file_path().empty(), "recovered in separate unsaved tab");
    check(app.editor().buf.modified() && app.editor().buf.file_text() == "draft\r\n", "draft contents");
    quit(app);
    check(!app.quit_requested(), "quit cancelled after recovery");
    answer = 1;
    quit(app);
    check(app.quit_requested(), "accept save on quit");
    check(read_file(copy) == "draft\r\n" && read_file(opts.open + "/src/main.c") == "external",
          "save recovered copy without overwriting original");
    app.shutdown();
    check(fs::is_empty(opts.data_dir + "/recovery"), "stale recovery after clean shutdown");
}

void run(const std::string& repo, const std::string& dir) {
    ide::Options opts;
    opts.repo = repo;
    opts.data_dir = dir + "/data";
    opts.open = dir + "/project";
    fs::create_directories(opts.open + "/src");
    fs::create_directories(opts.data_dir);
    std::ofstream(opts.open + "/project.ini") << "[project]\nname = audit\ntarget = avr-atmega328p\n";
    std::ofstream(opts.open + "/src/main.c") << "int main(void){return 0;}\r\n";
    std::ofstream(opts.open + "/src/second.c") << "other";
    // Pass compiler discovery, but never execute any real compiler in this test.
    std::ofstream(dir + "/avr-gcc").close();
    const char* path = std::getenv("PATH");
    check(setenv("PATH", (dir + ":" + (path ? path : "")).c_str(), 1) == 0, "set test PATH");
    check(setenv("SDL_VIDEO_DRIVER", "offscreen", 1) == 0, "set offscreen driver");
    check(setenv("SDL_RENDER_DRIVER", "software", 1) == 0, "set software renderer");

    const pid_t child = fork();
    check(child >= 0, "fork");
    if (child == 0) {
        try {
            first_run(opts);
        } catch (const std::exception& e) {
            std::cerr << "First instance: " << e.what() << '\n';
        }
        std::_Exit(1);
    }
    int status = 0;
    pid_t waited;
    do { waited = waitpid(child, &status, 0); } while (waited < 0 && errno == EINTR);
    check(waited == child && WIFEXITED(status) && WEXITSTATUS(status) == 0, "first instance failed");
    after_crash(opts);
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    std::string dir;
    try {
        auto pattern = (fs::temp_directory_path() / "glitch-recovery-XXXXXX").string();
        check(mkdtemp(pattern.data()) != nullptr, "create temporary directory");
        dir = pattern;
        run(argv[1], dir);
        fs::remove_all(dir);
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "Recovery test: " << e.what() << '\n';
        std::error_code ec;
        if (!dir.empty()) fs::remove_all(dir, ec);
        return 1;
    }
}
