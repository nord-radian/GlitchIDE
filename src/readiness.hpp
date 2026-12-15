#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "target.hpp"

namespace readiness {

struct BackendStatus {
    std::string backend;
    std::string tool;
    bool found = false;
    std::string path; // empty when not found or not a PATH tool
    bool builtin = false;
};

// Relevant flash backends for the target: default backend plus backends implied by
// debug_probe/configs, deduped, in stable order.
std::vector<std::string> flash_backends(const target::Target& t);

std::vector<BackendStatus> backend_statuses(const target::Target& t);

// Build blockers (empty means ready to build). Missing board/port is NOT a blocker.
std::vector<std::string> build_blockers(bool sdk_required, bool sdk_ok, bool compiler_ok);

} // namespace readiness
