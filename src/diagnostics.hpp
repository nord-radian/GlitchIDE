#pragma once

#include <string>

namespace diag {

// One compiler message: "file:line:col: error: text".
struct Diagnostic {
    std::string file;
    int line = 0;
    int col = 0;
    bool error = true;
    std::string message;
};

bool parse(const std::string& text, Diagnostic& out);

} // namespace diag
