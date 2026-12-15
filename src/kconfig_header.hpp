#pragma once

#include <map>
#include <utility>
#include <set>
#include <string>
#include <vector>

#include "kconfig.hpp"
#include "kconfig_eval.hpp"

namespace kconfig {

// Renames from sdkconfig.rename files: a deprecated option and the option that replaces it.
struct Renames {
    std::map<std::string, std::string> map;  // deprecated name -> new name (without CONFIG_)
    std::vector<std::pair<std::string, std::string>> pairs;  // the same, in the order the files list them
    std::set<std::string> inversions;        // deprecated names whose new option is inverted ("!CONFIG_NEW")
};

bool load_renames(const std::vector<std::string>& paths, Renames& out, std::string& error);

// The C header written as sdkconfig.h: one #define CONFIG_* per symbol that is written with a value,
// then the deprecated aliases. `heading` goes first, as is.
std::string autoconf_header(const Database& db, const Values& values, const std::string& heading,
                            const Renames* renames = nullptr);

} // namespace kconfig
