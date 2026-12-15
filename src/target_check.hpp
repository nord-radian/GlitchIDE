#pragma once

#include <string>
#include <vector>

namespace target {

// One finding of the target check. Errors make `--check-targets` fail.
struct Finding {
    bool error = true;
    std::string target; // target file name without extension
    std::string text;
};

// Checks every target in `dir` (targets/*.json): loads, unique ids, memory
// regions not overlapping, flash offset inside a region, programmer settings
// complete, linker script present next to the target.
std::vector<Finding> check_targets(const std::string& dir);

} // namespace target
