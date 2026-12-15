#pragma once

#include <map>
#include <string>
#include <utility>
#include <vector>

#include "kconfig.hpp"

namespace kconfig {

// Value of every symbol in `db` with the defaults, selects and dependencies applied.
// Bool and tristate values are "y", "m" or "n"; other types keep their text, as in kconfiglib.
// `env` is the environment for `option env` symbols.
struct Values {
    std::vector<std::string> names;   // in the order of db.symbols
    std::vector<std::string> values;  // the value of each name
    std::vector<bool> written;        // the symbol gets a #define in the header (kconfiglib's _write_to_conf)
};

// `user` holds the values of sdkconfig and sdkconfig.defaults (name without CONFIG_ -> value).
bool evaluate(const Database& db, const std::vector<std::pair<std::string, std::string>>& env, Values& out,
              std::string& error, const std::map<std::string, std::string>& user = {});

// Tristate of a Kconfig expression over evaluated values: 2 for y, 1 for m, 0 for n.
int evaluate_expression(const Database& db, const Values& values, const std::string& expression);

} // namespace kconfig
