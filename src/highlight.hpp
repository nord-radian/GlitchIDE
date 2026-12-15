#pragma once

#include <string>
#include <vector>

namespace code {

enum class Tok { Plain, Keyword, Type, Comment, String, Number, Preproc };

struct Span {
    int begin = 0;
    int end = 0;
    Tok kind = Tok::Plain;
};

// For every line: is a block comment still open at its start.
std::vector<bool> comment_states(const std::vector<std::string>& lines);

// Colouring of one line, given whether a block comment is open at its start.
std::vector<Span> highlight_line(const std::string& line, bool in_comment);

} // namespace code
