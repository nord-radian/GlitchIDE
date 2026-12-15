#pragma once

#include <string>

#include "job.hpp"
#include "target.hpp"

namespace sdk {

// Downloads the SDK of the target into `cache_dir` (or reuses it) and returns the
// folder with its example and sources in `root`. Zip archives are fetched with curl
// and unpacked here; git sources are cloned with git.
int fetch(const target::Target& t, const std::string& cache_dir, const job::Log& log, std::string& root);

} // namespace sdk
