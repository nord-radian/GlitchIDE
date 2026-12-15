#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "target.hpp"

namespace pinout {

struct PinAssignment {
    std::string pin;      // pin name from target (PA0, GPIO2)
    std::string function; // selected function
    std::string mode;     // input, output, analog, af
    std::string pull;     // none, up, down
    std::string speed;    // low, med, high (optional)
    std::string label;    // user label
    bool locked = false;  // reserved/locked in UI logic
};

struct Pinout {
    std::string target; // target name/id this config belongs to
    std::vector<PinAssignment> pins;
};

struct Issue {
    std::string pin;
    std::string message;
};

bool load(const std::string& path, Pinout& out, std::string& error);
bool save(const std::string& path, const Pinout& p, std::string& error);

// Validate assignments against the target description.
// Returns issues (empty = ok). Checks: unknown pin, duplicate pin,
// function not supported by pin, basic duplicate peripheral-instance
// function conflict (same function string used twice, e.g. UART1_TX).
std::vector<Issue> validate(const target::Target& t, const Pinout& p);

std::string format_issues(const std::vector<Issue>& issues);

// Generate pin_config.h/.c in project dir (include/ and src/).
// Always writes a file (with TODO for unsupported targets) so the user
// gets a tangible artifact; returns false only on IO failure.
bool generate(const target::Target& t, const Pinout& p, const std::string& project_dir, std::string& error);

} // namespace pinout
