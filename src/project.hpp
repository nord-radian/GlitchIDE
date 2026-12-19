#pragma once

#include <map>
#include <string>
#include <vector>

namespace project {

// Per-configuration build overrides. An empty field means "use the global setting".
struct BuildEnv {
    std::string opt;
    std::string defines;
    std::string cflags;
    std::string ldflags;
};

// Contents of project.ini: the project name and the target it is built for.
// `linker` is the project's own linker script (relative to the project folder); empty: the target's.
// `env` is the active build configuration; `envs` holds overrides for named configurations.
struct Info {
    std::string dir;
    std::string name;
    std::string target;
    std::string linker;
    std::string env = "debug";
    std::map<std::string, BuildEnv> envs;
    bool local_sdk = false;
};

bool read(const std::string& dir, Info& out, std::string& error);
bool write(const Info& info, std::string& error);

// Effective build settings for a configuration: starts from `base` (global IDE settings) and applies
// non-empty overrides from info.envs[env_name]. Unknown env_name yields `base`.
BuildEnv env_settings(const Info& info, const std::string& env_name, const BuildEnv& base);

// A folder or file of the project, in tree order.
struct Entry {
    std::string rel;  // path inside the project, '/' separated
    std::string name; // last part of the path
    int depth = 0;    // 0 for the top level
    bool dir = false;
    bool vendor = false; // read-only item of the SDK folder; opened from the project copy when it exists, else from the SDK
};

// Folders and files in tree order: folders first, names sorted without case.
// Skip build/, hidden entries and legacy SDK overlays. Local SDKs are ordinary project files.
std::vector<Entry> scan(const std::string& dir);


// Creates the empty folders include/ (project headers) and lib/ (own libraries, one folder each).
// Existing folders are kept.
bool make_folders(const std::string& dir, std::string& error);

// Names that may be given to files and folders.
bool valid_name(const std::string& name);

// project.ini cannot be renamed, moved or removed: without it the folder is no longer a project.
bool locked(const std::string& rel);

// Paths are relative to the project folder. Each operation fails when the target already exists.
bool create_file(const std::string& dir, const std::string& rel, std::string& error);
bool create_dir(const std::string& dir, const std::string& rel, std::string& error);
bool move_entry(const std::string& dir, const std::string& from, const std::string& to, std::string& error);
bool remove_entry(const std::string& dir, const std::string& rel, std::string& error);

} // namespace project
