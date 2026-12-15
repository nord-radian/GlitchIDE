#pragma once

#include <map>
#include <string>

#include "kconfig.hpp"
#include "kconfig_eval.hpp"
#include "kconfig_header.hpp"

namespace kconfig {

// Values of an sdkconfig or sdkconfig.defaults file: `CONFIG_NAME=value` and `# CONFIG_NAME is not set`.
// Names renamed by sdkconfig.rename are stored under their new name.
bool load_config(const std::string& path, const Renames* renames, std::map<std::string, std::string>& values,
                 std::string& error);

// The CMake include file (sdkconfig.cmake): `set(CONFIG_NAME "value")` for every symbol written, then CONFIGS_LIST
// and the deprecated options.
std::string cmake_include(const Database& db, const Values& values, const std::string& heading,
                          const Renames* renames = nullptr);

// The JSON file (sdkconfig.json): the typed value of every symbol written, keys sorted.
std::string json_values(const Database& db, const Values& values);

} // namespace kconfig
