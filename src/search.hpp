#pragma once

#include <cstddef>
#include <map>
#include <string>
#include <vector>

namespace search {

struct Options {
    bool case_sensitive = false;
    std::size_t max_results = 500;
    std::size_t max_file_bytes = 1024 * 1024; // skip files larger than 1 MiB
    bool whole_word = false;
    bool preview = false;
    std::map<std::string,std::string> buffers; // unsaved project sources by relative path
};

struct Match {
    std::string file; // path relative to project dir, '/' separated
    int line = 1;     // 1-based
    int column = 1;   // 1-based, byte/char offset in line
    std::string text; // matching line (trimmed of trailing newline)
};

struct Result {
    std::vector<Match> matches;
    std::map<std::string,std::string> originals;
    bool truncated = false; // true when max_results was reached
    std::size_t files_scanned = 0;
};

// Searches text files under project_dir. If case_sensitive is false, matching is case-insensitive for ASCII and Russian.
// Returns matches in stable file order (as provided by scan/order) then line order.
Result search_project(const std::string& project_dir, const std::string& query, const Options& options = {});

} // namespace search
