#pragma once

#include <set>
#include <string>
#include <vector>

#include "glob.hpp"
#include "target.hpp"

namespace sdk_files {

// Preserve link order while avoiding duplicate objects from overlapping patterns.
inline std::vector<std::string> sources(const target::Target& target, const std::string& root,
                                        bool project_supplies_main) {
    std::vector<std::string> result;
    std::set<std::string> seen;
    for (const auto& pattern : target.sources) {
        for (const auto& rel : glob::expand(root, pattern)) {
            if (project_supplies_main && rel == target.app_main) continue;
            if (seen.insert(rel).second) result.push_back(rel);
        }
    }
    return result;
}

} // namespace sdk_files
