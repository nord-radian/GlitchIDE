#pragma once

#include <string>
#include <vector>

// The compilation database (compile_commands.json) that clangd reads to know
// how every source of the project is compiled.
namespace compile_db {

// One entry: the compiler command, the working directory it runs in, and the
// source file it compiles.
struct Unit {
    std::string command;
    std::string directory;
    std::string file;
};

// The JSON text of a compilation database. Quotes, backslashes and control
// characters are escaped; the order of the units is kept.
std::string to_json(const std::vector<Unit>& units);

// Writes compile_commands.json to `path`. Returns false and an explanation in
// `error` when the file cannot be written.
bool write_file(const std::string& path, const std::vector<Unit>& units, std::string& error);

} // namespace compile_db
