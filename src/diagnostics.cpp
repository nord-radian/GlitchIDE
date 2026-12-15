#include "diagnostics.hpp"

#include <regex>

namespace diag {

bool parse(const std::string& text, Diagnostic& out) {
    static const std::regex pattern(R"(^(.+?):(\d+):(\d+): (fatal error|error|warning): (.*)$)");
    std::smatch m;
    if (!std::regex_match(text, m, pattern)) return false;
    out.file = m[1];
    out.line = std::stoi(m[2]);
    out.col = std::stoi(m[3]);
    out.error = m[4] != "warning";
    out.message = m[5];
    return true;
}

} // namespace diag
