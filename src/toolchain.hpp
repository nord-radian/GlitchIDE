#pragma once

#include <string>

#include "job.hpp"
#include "target.hpp"

namespace toolchain {

// "arm-none-eabi-" -> "arm-none-eabi": the name used for folders and settings keys.
std::string prefix_id(const std::string& prefix);

// File name of a tool, for example arm-none-eabi-gcc (with .exe on Windows).
std::string tool_name(const std::string& prefix, const std::string& tool);

// Command for a tool: the full path when `dir` is set, the bare name (found through PATH) otherwise.
std::string tool_command(const std::string& dir, const std::string& prefix, const std::string& tool);

// True when the compiler exists in `dir`, or in PATH when `dir` is empty.
bool available(const std::string& dir, const std::string& prefix);

// Folder in PATH that holds the compiler, empty when there is none.
std::string find_in_path(const std::string& prefix);

// Full path to an executable found in PATH, or the name itself when it already
// contains a path separator and exists. Empty when not found.
std::string find_program(const std::string& name);

// First line of `gcc --version`, empty when the compiler does not run.
std::string version(const std::string& dir, const std::string& prefix);

// Downloads the toolchain archive, unpacks it into `dest` and returns the folder with the tools in `bin_dir`.
int install(const target::Download& d, const std::string& prefix, const std::string& dest,
            const job::Log& log, std::string& bin_dir);

} // namespace toolchain
