#pragma once

#include <string>
#include <vector>

namespace kconfig {

enum class Type { Unknown, Bool, Tristate, String, Int, Hex, Float };

// One value a symbol gets from `default`, `select` or `imply`.
struct Clause {
    std::string expr;  // value or symbol name
    std::string cond;  // text after `if`, empty when unconditional
};

struct Symbol {
    std::string name;
    Type type = Type::Unknown;
    std::string prompt;
    std::string prompt_cond;
    std::string depends;            // text of all `depends on` and enclosing `if`/menu conditions
    std::vector<Clause> defaults;
    std::vector<Clause> selects;
    std::vector<Clause> implies;
    std::vector<std::string> ranges;  // "low high [if cond]" as written
    std::string help;
    std::string env;                // option env="..." value
    int choice = -1;                // index into choices, -1 when not in a choice
    int menu = -1;                  // index into menus, -1 at the top level
    bool menuconfig = false;
    std::string file;
    int line = 0;
};

struct Menu {
    std::string title;
    std::string depends;
    int parent = -1;
    std::string file;
    int line = 0;
};

struct Choice {
    std::string prompt;
    std::string depends;
    std::vector<Clause> defaults;  // `default MEMBER [if COND]`
    int menu = -1;
    std::string file;
    int line = 0;
};

// `set default NAME=VALUE [if COND]` from ESP-IDF: assigns a default to another symbol.
struct Assignment {
    std::string symbol;
    std::string value;
    std::string cond;
    std::string file;
    int line = 0;
};

struct Database {
    std::vector<Symbol> symbols;  // in order of definition
    std::vector<Menu> menus;
    std::vector<Choice> choices;
    std::vector<Assignment> assignments;
    std::string mainmenu;
};

// Parses a Kconfig file and everything it sources. `srctree` is the folder that `source` paths
// are relative to. Environment variables are expanded with the values in `env`.
bool parse(const std::string& path, const std::string& srctree, const std::vector<std::pair<std::string, std::string>>& env,
           Database& db, std::string& error);

} // namespace kconfig
