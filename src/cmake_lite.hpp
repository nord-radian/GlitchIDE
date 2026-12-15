#pragma once

#include <map>
#include <set>
#include <string>
#include <vector>

// A subset of the CMake language, enough to read the CMakeLists.txt files of ESP-IDF components:
// variables and lists, if/foreach/function, include and add_subdirectory, and the ESP-IDF
// registration calls. Build-system commands that do not affect the component graph are skipped.
namespace cmake {

// What a component declares in idf_component_register() and the related calls.
struct Component {
    std::string name;     // directory name, the component's name in ESP-IDF
    std::string dir;      // absolute path of the component directory
    std::vector<std::string> requires_public;   // REQUIRES
    std::vector<std::string> requires_private;  // PRIV_REQUIRES
    std::vector<std::string> srcs;              // SRCS, as written (relative to dir or absolute)
    std::vector<std::string> src_dirs;          // SRC_DIRS
    std::vector<std::string> exclude_srcs;      // EXCLUDE_SRCS
    std::vector<std::string> include_dirs;      // INCLUDE_DIRS
    std::vector<std::string> priv_include_dirs; // PRIV_INCLUDE_DIRS
    std::vector<std::string> ldfragments;       // LDFRAGMENTS
    std::string kconfig;                        // KCONFIG
    std::string kconfig_projbuild;              // KCONFIG_PROJBUILD
    std::string sdkconfig_rename;               // SDKCONFIG_RENAME
    bool whole_archive = false;                 // WHOLE_ARCHIVE
    bool registered = false;                    // idf_component_register was called

    // What the component adds to its own library through target_*() and the ESP-IDF helpers.
    // Paths are as written; relative ones are relative to `dir`, see resolve_path().
    struct SourceProperty {
        std::vector<std::string> files;
        std::string name;   // COMPILE_FLAGS, COMPILE_DEFINITIONS, ...
        std::string value;
    };
    struct Prebuilt {
        std::string name;   // target name as declared
        std::string path;   // absolute
        std::vector<std::string> needs;     // REQUIRES of the prebuilt library
    };
    std::vector<std::string> target_sources;        // target_sources() items
    std::vector<std::string> definitions;           // target_compile_definitions(), without -D
    std::vector<std::string> compile_options;       // target_compile_options()
    std::vector<std::string> public_includes;       // target_include_directories(PUBLIC|INTERFACE)
    std::vector<std::string> private_includes;      // target_include_directories(PRIVATE)
    std::vector<std::string> link_options;          // target_link_options()
    std::vector<std::string> link_libraries;        // target_link_libraries()
    std::vector<std::string> linker_scripts;        // target_linker_script(), absolute
    std::vector<SourceProperty> source_properties;  // set_source_files_properties()
    std::vector<std::string> esp_err_headers;       // idf_define_esp_err_codes(HEADERS)
    std::vector<Prebuilt> prebuilt;                 // add_prebuilt_library()
    std::vector<std::string> embed_files;           // target_add_binary_data(), absolute
    // idf_component_optional_requires(PUBLIC|PRIVATE names...): taken only when the named component is in the build.
    std::vector<std::string> optional_public;
    std::vector<std::string> optional_private;
};

struct Session {
    // Variables that every component sees: IDF_PATH, IDF_TARGET, the Kconfig values.
    std::map<std::string, std::string> globals;
    std::string idf_root;
    // Build and component properties set by the scripts (idf_build_set_property and the like).
    std::map<std::string, std::string> props;
    // false while the requirements are collected (CMAKE_BUILD_EARLY_EXPANSION), true when the
    // components of the build are known (BUILD_COMPONENTS is in props).
    bool full_build = false;
    // Commands that were skipped because they do not change the component graph.
    std::set<std::string> skipped;

    // Evaluates <dir>/CMakeLists.txt in the registration mode and fills `out`. Returns false with
    // `error` set on a syntax error or a message(FATAL_ERROR).
    bool component(const std::string& dir, Component& out, std::string& error);
};

// Loads the values of a sdkconfig.cmake file (set(CONFIG_X "y") lines) into `values`.
bool load_config(const std::string& path, std::map<std::string, std::string>& values, std::string& error);

} // namespace cmake
