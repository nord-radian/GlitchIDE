#pragma once

#include <map>
#include <string>
#include <vector>

#include "cmake_lite.hpp"

// Which ESP-IDF components a project is built from. Follows ESP-IDF's minimal build: the components
// required by the project's main component, transitively through REQUIRES and PRIV_REQUIRES, plus the
// components every other component requires (__COMPONENT_REQUIRES_COMMON).
namespace idf {

struct Project {
    std::string idf_root;                             // ESP-IDF tree
    std::string main_dir;                             // folder of the project's main component
    std::string project_dir;                          // project root (for components/ and EXTRA_COMPONENT_DIRS)
    std::map<std::string, std::string> config;        // values of sdkconfig.cmake (CONFIG_*)
    std::string target;                               // IDF_TARGET, for example esp32
    std::string arch;                                 // IDF_TARGET_ARCH, for example xtensa
    std::string idf_version;                          // for example v6.3.0
    std::vector<std::string> requires_common;         // the common requirements of the target
    std::vector<std::string> extra_component_dirs;    // extra component search dirs
    std::vector<std::string> components;              // optional explicit component allow/seed list (IDF COMPONENTS)
    bool bootloader = false;
};

// The registered components of the build, in ESP-IDF's order (dependencies first, the main component
// last). Returns false with `error` set when a requirement cannot be resolved.
bool resolve(const Project& project, std::vector<cmake::Component>& build, std::string& error);

enum class LinkItemKind { Component, Prebuilt };

// One item in the ldgen link walk, in the order ldgen feeds libraries to the linker script
// generator (DFS preorder from the executable over LINK_LIBRARIES, interface targets included
// in the walk but marked no-archive).
struct LinkItem {
    LinkItemKind kind = LinkItemKind::Component;
    std::string name;       // component name, or prebuilt target name
    std::string archive;    // lib<name>.a for components, filename/path token for prebuilts
    bool has_archive = true;
};

// The ldgen library order for a resolved build: the same DFS preorder ESP-IDF's ldgen uses
// (exe links to every build component in postorder, each component links to
// [common minus self] + own public + [common minus self] + own private, then prebuilt link libs).
std::vector<LinkItem> ldgen_link_order(const Project& project,
                                       const std::vector<cmake::Component>& build);


} // namespace idf
