#include <SDL3/SDL.h>

#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "app.hpp"
#include "catalog.hpp"
#include "selftest.hpp"
#include "target.hpp"
#include "target_check.hpp"

// Данные (targets/, tools/, templates/, fonts/) ищутся рядом с бинарником (переносимый архив),
// затем в <prefix>/share/glitch-ide (установка), затем в исходниках (сборка из дерева).
static std::string find_repo() {
    namespace fs = std::filesystem;
    std::vector<fs::path> candidates;
    if (const char* base = SDL_GetBasePath()) {
        candidates.push_back(fs::u8path(base));
        candidates.push_back(fs::u8path(base) / ".." / "share" / "glitch-ide");
        // Ninja compiles src/main.cpp relative to the build directory.
        candidates.push_back(fs::u8path(base) / fs::path(__FILE__).parent_path().parent_path());
    }
    for (const fs::path& dir : candidates) {
        std::error_code ec;
        if (fs::is_regular_file(dir / "targets" / "index.json", ec)) return dir.u8string();
    }
    return ".";
}

int main(int argc, char** argv) {
    ide::Options options;
    options.repo = find_repo();
    ide::SelftestOptions test;
    test.repo = options.repo;
    test.target = "k1986ve92";
    test.shot_dir = ".";
    test.work_dir = ".";
    bool selftest = false;
    bool check_targets = false;
    bool build_index = false;
    bool ui_shots = false;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const bool has_value = i + 1 < argc;
        if (a == "--check-targets") {
            check_targets = true;
        } else if (a == "--build-index") {
            build_index = true;
        } else if (a == "--sdk" && has_value) {
            options.sdk = argv[++i];
        } else if (a == "--data" && has_value) {
            options.data_dir = argv[++i];
        } else if (a == "--target" && has_value) {
            test.target = argv[++i];
        } else if (a == "--shots" && has_value) {
            test.shot_dir = argv[++i];
        } else if (a == "--work" && has_value) {
            test.work_dir = argv[++i];
        } else if (a == "--selftest") {
            selftest = true;
        } else if (a == "--ui-shots") {
            ui_shots = true;
        } else if (!a.empty() && a[0] != '-') {
            options.open = a;
        }
    }

    if (check_targets) {
        const std::string dir = options.repo + "/targets";
        int errors = 0;
        for (const target::Finding& f : target::check_targets(dir)) {
            if (f.error) ++errors;
            std::printf("%s %s: %s\n", f.error ? "ошибка" : "инфо", f.target.c_str(), f.text.c_str());
        }
        std::vector<std::string> problems;
        std::printf("целей: %zu, ошибок: %d\n", target::scan(dir, problems).size(), errors);
        return errors ? 1 : 0;
    }

    if (build_index) {
        const std::string dir = options.repo + "/targets";
        std::vector<std::string> problems;
        const std::vector<target::IndexEntry> entries = target::scan(dir, problems);
        for (const std::string& p : problems) std::printf("ошибка: %s\n", p.c_str());
        if (!problems.empty()) return 1;
        std::string error;
        if (!target::write_index(dir, entries, error)) {
            std::printf("%s\n", error.c_str());
            return 1;
        }
        std::printf("индекс: %zu целей\n", entries.size());
        return 0;
    }

    ide::App app(options);
    if (!app.init()) {
        app.shutdown();
        return 1;
    }
    int rc = 0;
    if (selftest) {
        rc = ide::run_selftest(app, test);
    } else if (ui_shots) {
        rc = ide::run_window_shots(app, test);
    } else {
        while (!app.quit_requested()) {
            SDL_Event e;
            while (SDL_PollEvent(&e)) app.dispatch(e);
            app.frame();
        }
    }
    app.shutdown();
    return rc;
}
