#pragma once

#include <string>
#include <vector>

#include "job.hpp"

namespace tools {

// One downloadable tool. Every entry is pinned by URL and sha256; the IDE never
// trusts a file it has not checked against the digest written here.
struct Tool {
    std::string name;     // the name the IDE looks for: openocd, dfu-util, avrdude, esptool
    std::string version;
    std::string platform; // linux-x64 or win-x64
    std::string url;
    std::string sha256;
    std::string archive;  // tar.gz, tar.xz or zip
    std::string entry;    // path of the executable inside the archive, with its top folder
};

// The pinned tools, all versions and platforms. Read from tools/manifest.json by load_manifest.
const std::vector<Tool>& manifest();
bool load_manifest(const std::string& path, std::string& error);
void set_manifest(std::vector<Tool> tools);

// linux-x64 or win-x64, for the system this build runs on.
std::string host_platform();

// The folder where tools are installed: <data>/tools. Set once at start.
void set_root(const std::string& dir);
const std::string& root();

// <root>/<name>/<version>/<platform>
std::string install_dir(const Tool& t);
// The executable of an installed tool.
std::string entry_path(const Tool& t);
bool installed(const Tool& t);

// The installed executable of the tool called `name` for this platform, empty when none.
std::string find(const std::string& name);

// Downloads the archive, checks its sha256, unpacks it into install_dir.
// Returns 0 when the tool is installed; a failed check removes the archive.
int install(const Tool& t, const job::Log& log);

} // namespace tools
