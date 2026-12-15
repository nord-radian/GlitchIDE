#pragma once

#include <functional>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

// Linker script generation from the ESP-IDF linker fragments (.lf files), the same result as IDF's ldgen.
namespace ldgen {

// Output flags of a mapping entry: SURROUND(sym), ALIGN(n[, pre][, post]), KEEP(), SORT(first[, second]).
struct EntryFlag {
    enum class Kind { Surround, Align, Keep, Sort };
    Kind kind = Kind::Keep;
    std::string symbol;                 // Surround
    std::string alignment;              // Align
    bool pre = true;                    // Surround, Align
    bool post = true;                   // Surround, Align
    std::string first, second;          // Sort: "name", "alignment", "init_priority" or empty

    bool operator==(const EntryFlag& o) const;
};

// `section -> target` followed by its flags, one item of a mapping entry with flags.
struct Flag {
    std::string section;
    std::string target;
    std::vector<EntryFlag> flags;

    bool operator==(const Flag& o) const;
};

enum class FragmentKind { Sections, Scheme, Mapping };

using MappingEntry = std::tuple<std::string, std::string, std::string>;  // object, symbol ("" if none), scheme

struct Fragment {
    FragmentKind kind = FragmentKind::Sections;
    std::string name;
    std::string path;
    std::set<std::string> sections;                    // Sections: entries such as ".text" or ".text+"
    std::set<std::pair<std::string, std::string>> scheme;  // Scheme: (sections, target)
    std::string archive;                               // Mapping
    std::set<MappingEntry> entries;                    // Mapping
    std::map<MappingEntry, std::vector<Flag>> flags;   // Mapping: flags of entries written with `;`
};

// Evaluates the condition of an `if`/`elif` line. Returns false with `error` set when it cannot be evaluated.
using ConditionFn = std::function<bool(const std::string& expression, bool& value, std::string& error)>;

bool parse_fragment_file(const std::string& path, const ConditionFn& condition, std::vector<Fragment>& out,
                         std::string& error);

// Input sections of the objects of one static library, as `objdump -h` lists them.
struct Library {
    std::string name;                                                 // base name, e.g. libesp_system.a
    std::map<std::string, std::vector<std::string>> objects;          // object name -> section names
};

bool read_library(const std::string& path, Library& out, std::string& error);

// One line of the output linker script: a command and where it may be placed by the template.
struct Rule {
    std::string text;
    bool tied = false;
    bool mutable_ = false;
};

using Commands = std::map<std::string, std::vector<Rule>>;  // target -> rules in output order

// Generates the commands for all fragments over the libraries.
class Generation {
public:
    bool add_fragments(const std::vector<Fragment>& fragments, std::string& error);
    bool generate(const std::vector<Library>& libraries, bool non_contiguous_sram, Commands& out, std::string& error);

private:
    std::map<std::string, Fragment> schemes_, placements_, mappings_;
    std::vector<std::string> mapping_order_;
};

// Writes the linker script from the template: each [target] line is replaced with the rules of that target.
bool fill_template(const std::string& template_path, const Commands& commands, std::string& out, std::string& error);

} // namespace ldgen
