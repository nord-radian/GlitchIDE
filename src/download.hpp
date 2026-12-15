#pragma once

#include <string>

#include "job.hpp"

namespace download {

// Quotes a single shell argument.
std::string quote_arg(const std::string& s);

// Builds the curl command used for downloads (writes to dest).
std::string build_command(const std::string& url, const std::string& dest);

// Downloads url to dest. Returns 0 on success.
// Logs a clear message if curl could not be started (rc == -1).
int download_file(const std::string& url, const std::string& dest, const job::Log& log);

} // namespace download
