#include "editor_files.hpp"

#include <filesystem>
#include <iostream>
#include <random>
#include <system_error>
#ifndef _WIN32
#include <csignal>
#include <sys/resource.h>
#endif

namespace fs = std::filesystem;
using namespace editor_files;

int main() {
    int failures = 0;
    auto check = [&](bool ok, const char* message) {
        if (!ok) { ++failures; std::cerr << "FAIL " << message << '\n'; }
    };
    const auto root = fs::temp_directory_path() / ("glitch-save-test-" + std::to_string(std::random_device{}()));
    if (!fs::create_directory(root)) return 1;
    const auto file = (root / fs::u8path("правки проба.c")).u8string();
    Contents state;
    std::string err;
    check(read(file, state, err) && !state, "missing");
    check(save(file, "", state, err), "create empty");
    check(read(file, state, err) && state && state->empty(), "read empty");
    const std::string first = "old\r\n";
    check(save(file, first, state, err), "replace");
    check(!save(file, "oops", state, err), "stale baseline");
    check(!save(file, "oops", std::nullopt, err), "file appeared");
    check(read(file, state, err) && state == first, "original intact after conflict");
    check(!save((root / "missing" / "new.c").u8string(), first, std::nullopt, err), "missing parent");
    check(!read(root.u8string(), state, err), "directory not a file");
    check(same_file(file, (root / "." / fs::u8path(file).filename()).u8string()), "alias");
#ifndef _WIN32
    fs::create_symlink(fs::u8path(file), root / "alias");
    check(same_file(file, (root / "alias").u8string()), "symlink");
    fs::permissions(fs::u8path(file), fs::perms::owner_read | fs::perms::owner_write | fs::perms::owner_exec);
    check(save((root / "alias").u8string(), "old", first, err) && fs::is_symlink(root / "alias"), "preserve symlink");
    check((fs::status(fs::u8path(file)).permissions() & fs::perms::owner_exec) != fs::perms::none, "preserve mode");
    const auto original = std::signal(SIGXFSZ, SIG_IGN);
    rlimit prev{};
    if (getrlimit(RLIMIT_FSIZE, &prev) == 0) {
        rlimit limited = prev;
        limited.rlim_cur = 3;
        if (setrlimit(RLIMIT_FSIZE, &limited) == 0) {
            const bool saved = save(file, "123456789012345", "old", err);
            if (setrlimit(RLIMIT_FSIZE, &prev)) return 2;
            check(!saved && read(file, state, err) && state == "old", "short write preserves original");
        }
    }
    std::signal(SIGXFSZ, original);
#endif
    for (const auto& entry : fs::directory_iterator(root)) check(entry.path().extension() != ".tmp", "cleanup temp");
    auto draft = Draft::create(root.u8string());
    const std::string bytes = "\xef\xbb\xbfпривет\r\n";
    check(draft && draft->write(file, "older", err) && draft->write(file, bytes, err), "write snapshot");
    check(Draft::claim(root.u8string()).empty(), "live instance protected");
    draft.reset(); // lock released as on process exit
    auto claimed = Draft::claim(root.u8string());
    std::string name, restored;
    check(claimed.size() == 1 && claimed.front()->restore(name, restored) && name == file && restored == bytes,
          "restore latest snapshot including BOM and CRLF");
    if (!claimed.empty()) check(claimed.front()->discard(), "discard");
    claimed.clear();
    check(Draft::claim(root.u8string()).empty() && fs::is_empty(root / "recovery"), "no stale snapshot after discard");
    fs::remove_all(root);
    return failures ? 1 : 0;
}
