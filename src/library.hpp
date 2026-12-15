#pragma once

#include <string>
#include <vector>

#include "job.hpp"

namespace library {

struct Library {
    std::string name;
    std::string source;   // local | zip_file | zip_url
    std::string location; // path or URL
    std::string version;
    std::string sha256;
    bool enabled = true;
    bool managed = true; // false: directory exists in lib/ but not in libraries.json
    bool missing = false;
};

struct InstallOptions {
    std::string name;
    std::string location; // path or URL (source)
    std::string version;
    std::string sha256;
    bool enabled = true;
    bool replace = false; // replace existing installation/files
};

std::string libraries_path(const std::string& project_dir);

bool load(const std::string& project_dir, std::vector<Library>& out, std::string& error);
bool save(const std::string& project_dir, const std::vector<Library>& libs, std::string& error);

// Lists libraries from libraries.json merged with unmanaged directories found in lib/
// and lib/.disabled. Metadata entries keep their order; unmanaged entries are appended.
std::vector<Library> list(const std::string& project_dir, std::string& error);

bool valid_name(const std::string& name);
std::string normalize_name(const std::string& name);
std::string short_sha256(const std::string& sha256, std::size_t n = 8);
std::string file_sha256_hex(const std::string& path, std::string& error);

const Library* find(const std::vector<Library>& libs, const std::string& name);
Library* find(std::vector<Library>& libs, const std::string& name);

// Adds or replaces a metadata entry (by name). Does not install files.
void upsert(std::vector<Library>& libs, const Library& lib);
bool remove_metadata(std::vector<Library>& libs, const std::string& name);

// Filesystem locations.
std::string lib_dir(const std::string& project_dir, const std::string& name);
std::string disabled_dir(const std::string& project_dir, const std::string& name);

// Install a library into lib/<name> (or lib/.disabled/<name> when enabled is false) and
// record metadata in libraries.json. `opt.name` must be valid.
int install_local(const std::string& project_dir, const InstallOptions& opt, const job::Log& log, std::string& error);
int install_zip_file(const std::string& project_dir, const InstallOptions& opt, const job::Log& log, std::string& error);
int install_zip_url(const std::string& project_dir, const InstallOptions& opt, const job::Log& log, std::string& error);

// Reinstall using metadata (and optional overrides kept from metadata). For zip_url/zip_file
// re-downloads/re-unpacks; for local copies from stored location again.
int reinstall(const std::string& project_dir, const std::string& name, const job::Log& log, std::string& error);

// Remove library files (lib/<name> or lib/.disabled/<name>) and metadata.
bool remove(const std::string& project_dir, const std::string& name, std::string& error);

// Enable/disable by moving between lib/<name> and lib/.disabled/<name> and updating metadata.
bool set_enabled(const std::string& project_dir, const std::string& name, bool enabled, std::string& error);

} // namespace library
