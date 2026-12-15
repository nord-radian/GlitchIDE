#pragma once

#include <string>

#include "job.hpp"

namespace archive {

// Unpacks a zip archive into `dest`. Entries that would leave `dest` are skipped.
bool unpack_zip(const std::string& archive, const std::string& dest, const job::Log& log);

} // namespace archive
