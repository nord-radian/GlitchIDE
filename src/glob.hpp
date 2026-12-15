#pragma once

#include <string>
#include <vector>

namespace glob {

// Files under `root` that match `pattern` ('/' separated; '*', '?' and '**' are supported).
// Returns relative paths with '/' separators, sorted.
std::vector<std::string> expand(const std::string& root, const std::string& pattern);

} // namespace glob
