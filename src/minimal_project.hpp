#pragma once

#include <string>

#include "target.hpp"

// Project files for a Cortex-M target without a vendor template: a startup file, a linker
// script and main.c. The memory layout comes from the target's regions, the interrupt count from
// core_irq_count; nothing is taken from a vendor SDK.
namespace minimal_project {

// True for targets whose core is Cortex-M ("cortex-m3", "cortex-m4f", ...).
bool supports(const target::Target& t);

// Project-relative path of the linker script: ld/<target name>.ld.
std::string linker_path(const target::Target& t);

// Linker script with MEMORY from the FLASH and RAM regions, the vector table in FLASH,
// .data loaded into RAM from FLASH, and _estack at the end of RAM. Empty on error (see `error`).
std::string linker_script(const target::Target& t, std::string& error);

// Startup file in C: vector table, Reset_Handler, weak handlers that map to Default_Handler.
std::string startup_source(const target::Target& t);

// main.c for a new project: the same empty entry point as the built-in template.
std::string main_source();

// Writes src/main.c, src/startup.c and linker_path(t) into the project folder `dir`.
// Nothing is written when the linker script cannot be generated.
bool write(const target::Target& t, const std::string& dir, std::string& error);

} // namespace minimal_project
