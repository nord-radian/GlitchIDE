#include "minimal_project.hpp"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <utility>

namespace fs = std::filesystem;

namespace minimal_project {

namespace {

const char* const kSystemHandlers[] = {"NMI_Handler",     "HardFault_Handler", "MemManage_Handler",
                                       "BusFault_Handler", "UsageFault_Handler", "SVC_Handler",
                                       "DebugMon_Handler", "PendSV_Handler",     "SysTick_Handler"};

std::string hex(std::uint64_t v) {
    std::ostringstream s;
    s << "0x" << std::hex << v;
    return s.str();
}

const target::Region* region(const target::Target& t, const std::string& name) {
    for (const target::Region& r : t.regions) {
        if (r.name == name) return &r;
    }
    return nullptr;
}

} // namespace

bool supports(const target::Target& t) {
    return t.core.rfind("cortex-m", 0) == 0;
}

std::string linker_path(const target::Target& t) {
    return "ld/" + t.name + ".ld";
}

std::string linker_script(const target::Target& t, std::string& error) {
    const target::Region* flash = region(t, "FLASH");
    const target::Region* ram = region(t, "RAM");
    if (!flash || !ram || flash->length == 0 || ram->length == 0) {
        error = "в описании цели " + t.name + " нет регионов FLASH и RAM с ненулевым размером";
        return "";
    }
    std::ostringstream s;
    s << "/* Линкер-скрипт сгенерирован IDE из описания памяти цели " << t.name << " (" << t.mcu << "). */\n"
      << "ENTRY(Reset_Handler)\n"
      << "\n"
      << "MEMORY\n"
      << "{\n"
      << "  FLASH (rx) : ORIGIN = " << hex(flash->origin) << ", LENGTH = " << hex(flash->length) << "\n"
      << "  RAM (rwx)  : ORIGIN = " << hex(ram->origin) << ", LENGTH = " << hex(ram->length) << "\n"
      << "}\n"
      << "\n"
      << "SECTIONS\n"
      << "{\n"
      << "  .isr_vector :\n"
      << "  {\n"
      << "    . = ALIGN(4);\n"
      << "    KEEP(*(.isr_vector))\n"
      << "    . = ALIGN(4);\n"
      << "  } > FLASH\n"
      << "\n"
      << "  .text :\n"
      << "  {\n"
      << "    . = ALIGN(4);\n"
      << "    *(.text)\n"
      << "    *(.text*)\n"
      << "    *(.glue_7)\n"
      << "    *(.glue_7t)\n"
      << "    . = ALIGN(4);\n"
      << "    _etext = .;\n"
      << "  } > FLASH\n"
      << "\n"
      << "  .rodata :\n"
      << "  {\n"
      << "    . = ALIGN(4);\n"
      << "    *(.rodata)\n"
      << "    *(.rodata*)\n"
      << "    . = ALIGN(4);\n"
      << "  } > FLASH\n"
      << "\n"
      << "  .ARM.extab : { *(.ARM.extab* .gnu.linkonce.armextab.*) } > FLASH\n"
      << "  .ARM : {\n"
      << "    __exidx_start = .;\n"
      << "    *(.ARM.exidx*)\n"
      << "    __exidx_end = .;\n"
      << "  } > FLASH\n"
      << "\n"
      << "  .preinit_array :\n"
      << "  {\n"
      << "    KEEP(*(.preinit_array*))\n"
      << "  } > FLASH\n"
      << "  .init_array :\n"
      << "  {\n"
      << "    KEEP(*(SORT(.init_array.*)))\n"
      << "    KEEP(*(.init_array*))\n"
      << "  } > FLASH\n"
      << "  .fini_array :\n"
      << "  {\n"
      << "    KEEP(*(SORT(.fini_array.*)))\n"
      << "    KEEP(*(.fini_array*))\n"
      << "  } > FLASH\n"
      << "\n"
      << "  _sidata = LOADADDR(.data);\n"
      << "  .data :\n"
      << "  {\n"
      << "    . = ALIGN(4);\n"
      << "    _sdata = .;\n"
      << "    *(.data)\n"
      << "    *(.data*)\n"
      << "    . = ALIGN(4);\n"
      << "    _edata = .;\n"
      << "  } > RAM AT > FLASH\n"
      << "\n"
      << "  .bss :\n"
      << "  {\n"
      << "    . = ALIGN(4);\n"
      << "    _sbss = .;\n"
      << "    *(.bss)\n"
      << "    *(.bss*)\n"
      << "    *(COMMON)\n"
      << "    . = ALIGN(4);\n"
      << "    _ebss = .;\n"
      << "  } > RAM\n"
      << "\n"
      << "  /* Стек растёт вниз от конца RAM. */\n"
      << "  _estack = ORIGIN(RAM) + LENGTH(RAM);\n"
      << "}\n";
    return s.str();
}

std::string startup_source(const target::Target& t) {
    const int irqs = t.core_irq_count > 0 ? t.core_irq_count : 0;
    std::ostringstream s;
    s << "/* Стартап сгенерирован IDE для цели " << t.name << " (" << t.mcu << "), без вендорского SDK.\n"
      << " * Внешние прерывания названы IRQ<номер>_Handler: переопределите нужный обработчик в своём коде. */\n"
      << "#include <stdint.h>\n"
      << "\n"
      << "extern char _estack[];\n"
      << "extern uint32_t _sidata[], _sdata[], _edata[], _sbss[], _ebss[];\n"
      << "extern void __libc_init_array(void);\n"
      << "extern void SystemInit(void) __attribute__((weak));\n"
      << "int main(void);\n"
      << "void Reset_Handler(void);\n"
      << "void Default_Handler(void);\n"
      << "\n";
    for (const char* name : kSystemHandlers) {
        s << "void " << name << "(void) __attribute__((weak, alias(\"Default_Handler\")));\n";
    }
    for (int i = 0; i < irqs; ++i) {
        s << "void IRQ" << i << "_Handler(void) __attribute__((weak, alias(\"Default_Handler\")));\n";
    }
    s << "\n"
      << "__attribute__((used, section(\".isr_vector\")))\n"
      << "void (* const g_pfnVectors[])(void) = {\n"
      << "    (void (*)(void))(&_estack),\n"
      << "    Reset_Handler,\n"
      << "    NMI_Handler,\n"
      << "    HardFault_Handler,\n"
      << "    MemManage_Handler,\n"
      << "    BusFault_Handler,\n"
      << "    UsageFault_Handler,\n"
      << "    0,\n"
      << "    0,\n"
      << "    0,\n"
      << "    0,\n"
      << "    SVC_Handler,\n"
      << "    DebugMon_Handler,\n"
      << "    0,\n"
      << "    PendSV_Handler,\n"
      << "    SysTick_Handler,\n";
    for (int i = 0; i < irqs; ++i) {
        s << "    IRQ" << i << "_Handler,\n";
    }
    s << "};\n"
      << "\n"
      << "void Default_Handler(void)\n"
      << "{\n"
      << "    for (;;) {\n"
      << "    }\n"
      << "}\n"
      << "\n"
      << "void Reset_Handler(void)\n"
      << "{\n"
      << "    const uint32_t *src = _sidata;\n"
      << "    uint32_t *dst = _sdata;\n"
      << "    while (dst < _edata) {\n"
      << "        *dst++ = *src++;\n"
      << "    }\n"
      << "    for (dst = _sbss; dst < _ebss; dst++) {\n"
      << "        *dst = 0;\n"
      << "    }\n"
      << "    if (SystemInit) {\n"
      << "        SystemInit();\n"
      << "    }\n"
      << "    __libc_init_array();\n"
      << "    main();\n"
      << "    for (;;) {\n"
      << "    }\n"
      << "}\n";
    return s.str();
}

std::string main_source() {
    return "/* Точка входа проекта. Код можно писать здесь или в других файлах папки src/. */\n"
           "int main(void)\n"
           "{\n"
           "    while (1) {\n"
           "    }\n"
           "}\n";
}

bool write(const target::Target& t, const std::string& dir, std::string& error) {
    const std::string ld = linker_script(t, error);
    if (ld.empty()) return false;

    const fs::path root = fs::u8path(dir);
    std::error_code ec;
    fs::create_directories(root / "src", ec);
    fs::create_directories(root / "ld", ec);
    if (ec) {
        error = "Не создана папка проекта: " + ec.message();
        return false;
    }
    const std::pair<fs::path, std::string> files[] = {
        {root / "src" / "main.c", main_source()},
        {root / "src" / "startup.c", startup_source(t)},
        {root / fs::u8path(linker_path(t)), ld},
    };
    for (const auto& file : files) {
        std::ofstream out(file.first, std::ios::binary | std::ios::trunc);
        out << file.second;
        if (!out) {
            error = "Не записан " + file.first.u8string();
            return false;
        }
    }
    return true;
}

} // namespace minimal_project
