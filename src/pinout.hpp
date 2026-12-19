#pragma once

#include <cstdint>
#include <optional>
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
    bool locked = false;
    std::string drive{};   // pp, od, os on K1921VK035
    std::string initial{}; // low, high or empty to keep the latch  // reserved/locked in UI logic
    std::string baud{}; // UART TX only, empty for pin routing without controller setup
};

struct Pinout {
    std::string target; // target name/id this config belongs to
    std::vector<PinAssignment> pins;
};

enum class Profile { Generic, VK035, STM32F1, STM32F4 };
Profile profile(const target::Target& t);
bool output_mode(const PinAssignment& a);
bool input_only(const target::Pin& pin);

struct Route {
    std::string name, tx, rx;
};
const std::vector<Route>& routes(const target::Target& t);
bool assign_route(const target::Target& t, Pinout& p, const std::string& name, std::string& error);

struct Issue {
    std::string pin;
    std::string message;
};

bool load(const std::string& path, Pinout& out, std::string& error,
          std::optional<std::string>* snapshot = nullptr);
bool save(const std::string& path, const Pinout& p, std::string& error,
          std::optional<std::string>* snapshot = nullptr);

// Validate assignments against the target description.
// Returns issues (empty = ok). Checks: unknown pin, duplicate pin,
// function not supported by pin, basic duplicate peripheral-instance
// function conflict (same function string used twice, e.g. UART1_TX).
std::vector<Issue> validate(const target::Target& t, const Pinout& p);

std::string format_issues(const std::vector<Issue>& issues);

// Preserve hand edits using the last generated pair in .glitch/generated.
bool generate(const target::Target& t, const Pinout& p, const std::string& project_dir, std::string& error);

} // namespace pinout
