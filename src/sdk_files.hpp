#pragma once

#include <string>
#include <vector>

#include "project.hpp"
#include "target.hpp"

namespace sdk_files {

// A file of the SDK that the target builds or includes. `rel` is relative to the SDK root, '/' separated.
struct File {
    std::string rel;
    bool header = false;
};

// Files of the SDK for the target, sorted by path: the target's sources, and the .h files of its
// include_dirs (recursively). The target's app_main is left out, as the project build leaves it out.
// Empty without an SDK folder. ESP-IDF targets give nothing: the IDF build owns its tree.
std::vector<File> list(const target::Target& t, const std::string& sdk_root);

// Install a target snapshot once. Existing snapshots are never merged or replaced.
bool install(const target::Target& target, const std::string& cache, const std::string& target_dir,
             const std::string& project, std::string& error);

// Entries of the virtual "sdk" folder for the project tree, in tree order, all marked as vendor.
// Empty when there are no files.
std::vector<project::Entry> tree_entries(const std::vector<File>& files);

// Copies sdk_root/rel to <project>/sdk/rel and records the copy in <project>/.glitch/origin.json
// (SDK folder, rev and commit from the target, the copied paths). An existing copy is kept as it is.
// `copy` gets the copy's path. False with `error` in Russian when the copy could not be made.
bool copy_to_project(const std::string& project_dir, const std::string& sdk_root, const std::string& rel,
                     const target::Target& t, std::string& copy, std::string& error);

// True for "sdk" and the paths under it: the tree's SDK folder, where the project's copies are shown.
bool is_sdk_rel(const std::string& rel);

} // namespace sdk_files
