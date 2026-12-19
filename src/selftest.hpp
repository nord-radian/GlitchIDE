#pragma once

#include <string>

#include "app.hpp"

namespace ide {

struct SelftestOptions {
    std::string repo;
    std::string target;   // цель, для которой проверяется полный цикл
    std::string shot_dir; // куда сохранить скриншоты
    std::string work_dir; // где создать проект для проверки
};

// Drives the windows with synthetic input: picks the target from the list, loads the SDK
// from the menu, creates a project, edits it, builds it with the toolbar and the menu,
// checks the firmware, opens the analysis window, breaks the code, checks diagnostics and
// clicks on them, fixes the code and builds again.
int run_selftest(App& app, const SelftestOptions& options);

// Saves screenshots of the windows of an open project: main window before and after the build,
// chip, programmers, serial monitor, settings (firmware and SDK tabs) and analysis.
int run_window_shots(App& app, const SelftestOptions& options);

} // namespace ide
