#pragma once

#include <map>
#include <string>
#include <vector>

#include "cmake_lite.hpp"

// The compilation units of the components of a build: their sources and the options each one is
// compiled with. The include directories follow CMake's usage requirements: a component sees the
// public include directories of the components it requires, transitively through public requirements.
namespace idf {

// The options every unit of one language gets from the ESP-IDF build itself (tools/cmake).
struct BaseFlags {
    std::vector<std::string> c;        // C sources
    std::vector<std::string> cxx;      // C++ sources
    std::vector<std::string> assembly; // .S and .s
    std::vector<std::string> defines;  // -D options for C and C++ sources
    std::vector<std::string> includes; // -I options every unit gets (the configuration folder first)
};

struct Unit {
    std::string component;             // name of the component the source belongs to
    std::string src;                   // absolute source path
    std::string obj;                   // object path relative to the build folder
    std::vector<std::string> includes; // -I options, absolute
    std::vector<std::string> defines;  // -D options
    std::vector<std::string> flags;    // all other compile options
};

// Units of the components in `build`, in its order. `common` are the requirements every component has. Returns false with `error` set when a source
// file of a component is missing.
bool make_units(const std::vector<cmake::Component>& build, const std::vector<std::string>& common,
                const BaseFlags& base, std::vector<Unit>& out, std::string& error, bool skip_main = true);

} // namespace idf
