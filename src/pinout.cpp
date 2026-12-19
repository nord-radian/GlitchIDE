#include "pinout.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

#include "json.hpp"
#include "editor_files.hpp"

namespace fs = std::filesystem;

namespace pinout {

namespace {

std::string escaped(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (static_cast<unsigned char>(c) < 0x20) {
            char buf[8]; std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(c)); out += buf;
        } else out += c;
    }
    return out;
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool has_function(const target::Pin& pin, const std::string& fn) {
    for (const std::string& f : pin.functions) {
        if (lower(f) == lower(fn)) return true;
    }
    return false;
}

const target::Pin* find_pin(const target::Target& t, const std::string& name) {
    for (const target::Pin& p : t.pins) {
        if (lower(p.name) == lower(name)) return &p;
    }
    return nullptr;
}

bool is_avr(const target::Target& t) {
    return t.core == "AVR" || t.prefix.rfind("avr-", 0) == 0;
}

bool is_stm32f1(const target::Target& t) {
    std::string fam = lower(t.family);
    std::string mcu = lower(t.mcu);
    return fam.find("stm32f1") != std::string::npos || mcu.find("stm32f1") != std::string::npos;
}

bool is_stm32f4(const target::Target& t) {
    std::string fam = lower(t.family);
    std::string mcu = lower(t.mcu);
    std::string name = lower(t.name);
    return fam.find("stm32f4") != std::string::npos || mcu.find("stm32f4") != std::string::npos ||
           name.find("stm32f4") != std::string::npos;
}

bool is_esp(const target::Target& t) {
    return t.engine == "esp-idf" || t.idf_target.rfind("esp32", 0) == 0;
}

std::string port_of(const target::Pin& p) {
    if (!p.port.empty()) return p.port;
    // Parse PA0 / PB13 style
    if (p.name.size() >= 3 && (p.name[0] == 'P' || p.name[0] == 'p')) {
        char c = static_cast<char>(std::toupper(static_cast<unsigned char>(p.name[1])));
        if (c >= 'A' && c <= 'K') return std::string(1, c);
    }
    return {};
}

int index_of(const target::Pin& p) {
    if (p.index >= 0) return p.index;
    // parse trailing number
    std::size_t i = p.name.size();
    while (i > 0 && std::isdigit(static_cast<unsigned char>(p.name[i - 1]))) --i;
    if (i == p.name.size()) return -1;
    return std::atoi(p.name.c_str() + i);
}

void write_json(const std::string& path, const Pinout& p, std::ostream& out) {
    (void)path;
    out << "{\n";
    out << "  \"target\": \"" << escaped(p.target) << "\",\n";
    out << "  \"pins\": [\n";
    for (std::size_t i = 0; i < p.pins.size(); ++i) {
        const PinAssignment& a = p.pins[i];
        out << "    {";
        out << "\"pin\": \"" << escaped(a.pin) << "\"";
        out << ", \"function\": \"" << escaped(a.function) << "\"";
        out << ", \"mode\": \"" << escaped(a.mode) << "\"";
        out << ", \"pull\": \"" << escaped(a.pull) << "\"";
        out << ", \"speed\": \"" << escaped(a.speed) << "\"";
        out << ", \"label\": \"" << escaped(a.label) << "\"";
        if (!a.baud.empty()) out << ", \"baud\": \"" << escaped(a.baud) << "\"";
        if (!a.drive.empty()) out << ", \"drive\": \"" << escaped(a.drive) << "\"";
        if (!a.initial.empty()) out << ", \"initial\": \"" << escaped(a.initial) << "\"";
        out << ", \"locked\": " << (a.locked ? "true" : "false");
        out << "}";
        if (i + 1 < p.pins.size()) out << ",";
        out << "\n";
    }
    out << "  ]\n";
    out << "}\n";
}

std::string fn_upper(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

bool is_output_fn(const std::string& fn) {
    const std::string f = fn_upper(fn);
    return f == "GPIO_OUTPUT" || f == "OUTPUT" || f.find("UART_TX") != std::string::npos ||
           f.find("SPI_SCK") != std::string::npos || f.find("SPI_MOSI") != std::string::npos ||
           f.find("SPI_NSS") != std::string::npos || f.find("I2C_SCL") != std::string::npos ||
           f.find("I2C_SDA") != std::string::npos || f.find("PWM") != std::string::npos;
}

bool is_input_fn(const std::string& fn) {
    const std::string f = fn_upper(fn);
    return f == "GPIO_INPUT" || f == "INPUT" || f.find("UART_RX") != std::string::npos ||
           f.find("SPI_MISO") != std::string::npos || f.find("EXTI") != std::string::npos ||
           f == "USB";
}

bool is_analog_fn(const std::string& fn) {
    const std::string f = fn_upper(fn);
    return f == "ADC" || f == "ANALOG" || f == "DAC" || f.find("ADC") != std::string::npos ||
           f.find("DAC") != std::string::npos || f.find("TOUCH") != std::string::npos ||
           f.find("COMP_IN") != std::string::npos || f.find("VREF") != std::string::npos ||
           f.find("OSC_IN") != std::string::npos || f.find("OSC_OUT") != std::string::npos;
}

std::string mode_for(const PinAssignment& a) {
    if (!a.mode.empty()) return lower(a.mode);
    if (is_analog_fn(a.function)) return "analog";
    if (is_output_fn(a.function)) return "output";
    if (is_input_fn(a.function)) return "input";
    return "af";
}

struct GenCtx {
    std::string h;
    std::string c;
};

void gen_header(GenCtx& g, const target::Target& t, const Pinout& p) {
    g.h += "#pragma once\n\n";
    g.h += "/* Generated from pinout.json by Glitch IDE. */\n";
    g.h += "/* Target: " + t.name + " (" + t.mcu + ") */\n\n";
    g.h += "#ifdef __cplusplus\nextern \"C\" {\n#endif\n\n";
    g.h += "void pin_config_init(void);\n\n";
    // Emit handy defines for labeled pins.
    for (const PinAssignment& a : p.pins) {
        if (a.label.empty()) continue;
        std::string sym = "PIN_";
        for (char c : a.label) {
            if (std::isalnum(static_cast<unsigned char>(c))) sym += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            else sym += '_';
        }
        g.h += "/* " + a.pin + " -> " + a.function + " */\n";
        g.h += "#define " + sym + "_NAME \"" + escaped(a.pin) + "\"\n";
    }
    if (!p.pins.empty()) g.h += "\n";
    g.h += "#ifdef __cplusplus\n}\n#endif\n";
}

void gen_common_c_preamble(GenCtx& g, const target::Target& t, const Pinout& p) {
    g.c += "/* Generated from pinout.json by Glitch IDE. */\n";
    g.c += "/* Target: " + t.name + " (" + t.mcu + ") */\n";
    g.c += "#include \"pin_config.h\"\n\n";
    g.c += "/* Pin assignments:\n";
    for (const PinAssignment& a : p.pins) {
        g.c += " *  " + a.pin + " : " + a.function;
        if (!a.mode.empty()) g.c += " mode=" + a.mode;
        if (!a.pull.empty()) g.c += " pull=" + a.pull;
        if (!a.label.empty()) g.c += " label=" + a.label;
        g.c += "\n";
    }
    if (p.pins.empty()) g.c += " *  (none)\n";
    g.c += " */\n\n";
}

void gen_avr(GenCtx& g, const target::Target& t, const Pinout& p) {
    gen_common_c_preamble(g, t, p);
    g.c += "#include <avr/io.h>\n\n";
    g.c += "void pin_config_init(void) {\n";
    if (p.pins.empty()) {
        g.c += "    /* No pin assignments. */\n";
        g.c += "}\n";
        return;
    }
    // Group by port
    struct PortBits { std::uint8_t ddr = 0; std::uint8_t port = 0; std::uint8_t has_ddr = 0; std::uint8_t has_port = 0; };
    std::map<std::string, PortBits> ports;
    std::vector<std::string> notes;
    for (const PinAssignment& a : p.pins) {
        const target::Pin* def = find_pin(t, a.pin);
        std::string port = def ? port_of(*def) : port_of(target::Pin{a.pin, "", -1, {}, -1, false, {}});
        int bit = def ? index_of(*def) : index_of(target::Pin{a.pin, "", -1, {}, -1, false, {}});
        if (port.empty() || bit < 0 || bit > 7) {
            notes.push_back("/* TODO: unsupported pin format: " + a.pin + " */");
            continue;
        }
        PortBits& pb = ports[port];
        const std::string mode = mode_for(a);
        if (mode == "output") {
            pb.ddr |= static_cast<std::uint8_t>(1u << bit);
            pb.has_ddr |= static_cast<std::uint8_t>(1u << bit);
        } else if (mode == "input" || mode == "analog") {
            // input: DDR bit 0
            pb.has_ddr |= static_cast<std::uint8_t>(1u << bit);
            if (lower(a.pull) == "up") { pb.port |= static_cast<std::uint8_t>(1u << bit); pb.has_port |= static_cast<std::uint8_t>(1u << bit); }
        } else {
            notes.push_back("/* TODO: " + a.pin + " function " + a.function + " needs peripheral init */");
        }
    }
    for (auto& kv : ports) {
        const std::string& port = kv.first;
        const PortBits& pb = kv.second;
        if (pb.has_ddr) {
            char buf[96];
            std::snprintf(buf, sizeof buf, "    DDR%s |= 0x%02X; /* outputs */\n", port.c_str(), static_cast<unsigned>(pb.ddr));
            // also clear inputs bits explicitly for clarity
            g.c += "    /* Port " + port + " */\n";
            if (pb.ddr) g.c += buf;
            std::uint8_t in_mask = static_cast<std::uint8_t>(pb.has_ddr & static_cast<std::uint8_t>(~pb.ddr));
            if (in_mask) {
                char b2[96]; std::snprintf(b2, sizeof b2, "    DDR%s &= (uint8_t)~0x%02X; /* inputs */\n", port.c_str(), static_cast<unsigned>(in_mask));
                g.c += b2;
            }
        }
        if (pb.has_port) {
            char buf[96];
            std::snprintf(buf, sizeof buf, "    PORT%s |= 0x%02X; /* pull-ups */\n", port.c_str(), static_cast<unsigned>(pb.port));
            g.c += buf;
        }
    }
    for (const std::string& n : notes) g.c += "    " + n + "\n";
    g.c += "}\n";
}

void gen_stm32f1(GenCtx& g, const target::Target& t, const Pinout& p) {
    gen_common_c_preamble(g, t, p);
    g.c += "#include <stdint.h>\n";
    g.c += "/* Minimal bare-metal STM32F1 GPIO init (no HAL dependency). */\n";
    g.c += "#define RCC_APB2ENR  (*(volatile uint32_t*)0x40021018u)\n";
    g.c += "#define GPIOA_CRL    (*(volatile uint32_t*)0x40010800u)\n";
    g.c += "#define GPIOA_CRH    (*(volatile uint32_t*)0x40010804u)\n";
    g.c += "#define GPIOA_ODR    (*(volatile uint32_t*)0x4001080Cu)\n";
    g.c += "#define GPIOB_CRL    (*(volatile uint32_t*)0x40010C00u)\n";
    g.c += "#define GPIOB_CRH    (*(volatile uint32_t*)0x40010C04u)\n";
    g.c += "#define GPIOB_ODR    (*(volatile uint32_t*)0x40010C0Cu)\n";
    g.c += "#define GPIOC_CRL    (*(volatile uint32_t*)0x40011000u)\n";
    g.c += "#define GPIOC_CRH    (*(volatile uint32_t*)0x40011004u)\n";
    g.c += "#define GPIOC_ODR    (*(volatile uint32_t*)0x4001100Cu)\n\n";
    g.c += "static void gpio_cfg(volatile uint32_t* crl, volatile uint32_t* crh, volatile uint32_t* odr, int pin, uint32_t cnf_mode, int pull_up) {\n";
    g.c += "    volatile uint32_t* cr = (pin < 8) ? crl : crh;\n";
    g.c += "    int shift = (pin % 8) * 4;\n";
    g.c += "    uint32_t v = *cr;\n";
    g.c += "    v &= ~(0xFu << shift);\n";
    g.c += "    v |= (cnf_mode & 0xFu) << shift;\n";
    g.c += "    *cr = v;\n";
    g.c += "    if (pull_up) *odr |= (1u << pin); else *odr &= ~(1u << pin);\n";
    g.c += "}\n\n";
    g.c += "void pin_config_init(void) {\n";
    // enable clocks
    std::set<std::string> ports;
    for (const PinAssignment& a : p.pins) {
        const target::Pin* def = find_pin(t, a.pin);
        std::string port = def ? port_of(*def) : port_of(target::Pin{a.pin, "", -1, {}, -1, false, {}});
        if (!port.empty()) ports.insert(port);
    }
    std::uint32_t apb2 = 0;
    if (ports.count("A")) apb2 |= (1u << 2);
    if (ports.count("B")) apb2 |= (1u << 3);
    if (ports.count("C")) apb2 |= (1u << 4);
    if (ports.count("D")) apb2 |= (1u << 5);
    if (ports.count("E")) apb2 |= (1u << 6);
    if (apb2) {
        char buf[96]; std::snprintf(buf, sizeof buf, "    RCC_APB2ENR |= 0x%08Xu; /* GPIO clocks */\n", static_cast<unsigned>(apb2));
        g.c += buf;
    }
    for (const PinAssignment& a : p.pins) {
        const target::Pin* def = find_pin(t, a.pin);
        std::string port = def ? port_of(*def) : port_of(target::Pin{a.pin, "", -1, {}, -1, false, {}});
        int bit = def ? index_of(*def) : index_of(target::Pin{a.pin, "", -1, {}, -1, false, {}});
        if (port.empty() || bit < 0 || bit > 15) {
            g.c += "    /* TODO: unsupported pin format: " + a.pin + " */\n";
            continue;
        }
        std::string crl = "GPIO" + port + "_CRL";
        std::string crh = "GPIO" + port + "_CRH";
        std::string odr = "GPIO" + port + "_ODR";
        const std::string mode = mode_for(a);
        const std::string f = fn_upper(a.function);
        std::uint32_t cnf_mode = 0x4; // input floating default
        int pull_up = 0;
        if (mode == "output") {
            cnf_mode = 0x2; // CNF=00 MODE=10 (2MHz push-pull)
            if (lower(a.speed) == "high") cnf_mode = 0x3;
            else if (lower(a.speed) == "medium" || lower(a.speed) == "med") cnf_mode = 0x1;
        } else if (mode == "analog") {
            cnf_mode = 0x0;
        } else if (mode == "input") {
            if (lower(a.pull) == "up" || lower(a.pull) == "down") {
                cnf_mode = 0x8; // input pull-up/pull-down
                pull_up = (lower(a.pull) == "up") ? 1 : 0;
            } else {
                cnf_mode = 0x4; // floating input
            }
        } else {
            // AF: push-pull output or input depending on function
            if (is_output_fn(a.function)) {
                cnf_mode = 0xA; // CNF=10 MODE=10 AF push-pull 2MHz
                if (lower(a.speed) == "high") cnf_mode = 0xB;
                else if (lower(a.speed) == "medium" || lower(a.speed) == "med") cnf_mode = 0x9;
            } else {
                cnf_mode = 0x4; // AF input floating
            }
        }
        char buf[160];
        std::snprintf(buf, sizeof buf, "    gpio_cfg(&%s, &%s, &%s, %d, 0x%Xu, %d); /* %s %s */\n",
                      crl.c_str(), crh.c_str(), odr.c_str(), bit, static_cast<unsigned>(cnf_mode), pull_up,
                      a.pin.c_str(), a.function.c_str());
        g.c += buf;
        if (f.find("EXTI") != std::string::npos || f.find("UART") != std::string::npos || f.find("SPI") != std::string::npos || f.find("I2C") != std::string::npos || f.find("USB") != std::string::npos || f.find("ADC") != std::string::npos || f.find("PWM") != std::string::npos) {
            g.c += "    /* NOTE: " + a.pin + " " + a.function + " needs peripheral clock/config beyond GPIO. */\n";
        }
    }
    if (p.pins.empty()) g.c += "    /* No pin assignments. */\n";
    g.c += "}\n";
}

void gen_stm32f4(GenCtx& g, const target::Target& t, const Pinout& p) {
    gen_common_c_preamble(g, t, p);
    g.c += "#include \"stm32f4xx.h\"\n\n";
    g.c += "void pin_config_init(void) {\n";
    // collect ports
    std::set<std::string> ports;
    for (const PinAssignment& a : p.pins) {
        const target::Pin* def = find_pin(t, a.pin);
        std::string port = def ? port_of(*def) : port_of(target::Pin{a.pin, "", -1, {}, -1, false, {}});
        if (!port.empty()) ports.insert(port);
    }
    if (!ports.empty()) {
        g.c += "    /* Enable GPIO clocks. */\n";
        for (const std::string& port : ports) {
            // RCC_AHB1ENR_GPIOAEN etc. are standard CMSIS defines.
            g.c += "    RCC->AHB1ENR |= RCC_AHB1ENR_GPIO" + port + "EN;\n";
        }
        g.c += "    (void)RCC->AHB1ENR; /* readback for delay */\n\n";
    }
    for (const PinAssignment& a : p.pins) {
        const target::Pin* def = find_pin(t, a.pin);
        std::string port = def ? port_of(*def) : port_of(target::Pin{a.pin, "", -1, {}, -1, false, {}});
        int bit = def ? index_of(*def) : index_of(target::Pin{a.pin, "", -1, {}, -1, false, {}});
        if (port.empty() || bit < 0 || bit > 15) {
            g.c += "    /* TODO: unsupported pin format: " + a.pin + " */\n";
            continue;
        }
        const std::string mode = mode_for(a);
        const std::string f = fn_upper(a.function);
        const std::string gp = "GPIO" + port;
        const int shift2 = bit * 2;
        char buf[256];

        g.c += "    /* " + a.pin + " : " + a.function;
        if (!a.mode.empty()) g.c += " mode=" + a.mode;
        if (!a.pull.empty()) g.c += " pull=" + a.pull;
        g.c += " */\n";

        // MODER
        unsigned moder = 0; // input
        if (mode == "output") moder = 1u;
        else if (mode == "af") moder = 2u;
        else if (mode == "analog") moder = 3u;
        std::snprintf(buf, sizeof buf, "    %s->MODER &= ~(3u << %d);\n", gp.c_str(), shift2);
        g.c += buf;
        if (moder != 0) {
            std::snprintf(buf, sizeof buf, "    %s->MODER |= (%uu << %d);\n", gp.c_str(), moder, shift2);
            g.c += buf;
        }

        // OTYPER (push-pull = 0)
        std::snprintf(buf, sizeof buf, "    %s->OTYPER &= ~(1u << %d);\n", gp.c_str(), bit);
        g.c += buf;

        // OSPEEDR
        unsigned speed = 0; // low
        const std::string sp = lower(a.speed);
        if (sp == "low") speed = 0u;
        else if (sp == "medium" || sp == "med") speed = 1u;
        else if (sp == "high") speed = 2u;
        else if (sp == "very_high" || sp == "veryhigh") speed = 3u;
        else if (mode == "output" || mode == "af") speed = 1u; // reasonable default
        std::snprintf(buf, sizeof buf, "    %s->OSPEEDR &= ~(3u << %d);\n", gp.c_str(), shift2);
        g.c += buf;
        if (speed != 0) {
            std::snprintf(buf, sizeof buf, "    %s->OSPEEDR |= (%uu << %d);\n", gp.c_str(), speed, shift2);
            g.c += buf;
        }

        // PUPDR
        unsigned pupd = 0;
        const std::string pl = lower(a.pull);
        if (pl == "up") pupd = 1u;
        else if (pl == "down") pupd = 2u;
        std::snprintf(buf, sizeof buf, "    %s->PUPDR &= ~(3u << %d);\n", gp.c_str(), shift2);
        g.c += buf;
        if (pupd != 0) {
            std::snprintf(buf, sizeof buf, "    %s->PUPDR |= (%uu << %d);\n", gp.c_str(), pupd, shift2);
            g.c += buf;
        }

        // Initial ODR (for pull-up where needed / sane default)
        if (pl == "up") {
            std::snprintf(buf, sizeof buf, "    %s->ODR |= (1u << %d);\n", gp.c_str(), bit);
            g.c += buf;
        } else {
            std::snprintf(buf, sizeof buf, "    %s->ODR &= ~(1u << %d);\n", gp.c_str(), bit);
            g.c += buf;
        }

        if (mode == "af") {
            g.c += "    /* TODO: set AFR" + std::string(bit < 8 ? "L" : "H") + " for " + a.function +
                   " (AF number not set in MVP; MODER set to alternate). */\n";
        }
        if (f.find("EXTI") != std::string::npos || f.find("UART") != std::string::npos || f.find("USART") != std::string::npos ||
            f.find("SPI") != std::string::npos || f.find("I2C") != std::string::npos || f.find("USB") != std::string::npos ||
            f.find("ADC") != std::string::npos || f.find("PWM") != std::string::npos || f.find("TIM") != std::string::npos) {
            g.c += "    /* NOTE: " + a.pin + " " + a.function + " needs peripheral clock/config beyond GPIO. */\n";
        }
    }
    if (p.pins.empty()) g.c += "    /* No pin assignments. */\n";
    g.c += "}\n";
}

void gen_esp(GenCtx& g, const target::Target& t, const Pinout& p) {
    gen_common_c_preamble(g, t, p);
    g.c += "#if __has_include(\"driver/gpio.h\")\n";
    g.c += "#include \"driver/gpio.h\"\n";
    g.c += "#define GLITCH_HAS_GPIO 1\n";
    g.c += "#else\n";
    g.c += "#define GLITCH_HAS_GPIO 0\n";
    g.c += "#endif\n\n";
    g.c += "void pin_config_init(void) {\n";
    g.c += "#if GLITCH_HAS_GPIO\n";
    for (const PinAssignment& a : p.pins) {
        const target::Pin* def = find_pin(t, a.pin);
        int gpio = def ? index_of(*def) : index_of(target::Pin{a.pin, "", -1, {}, -1, false, {}});
        if (gpio < 0) { g.c += "    /* TODO: unsupported pin format: " + a.pin + " */\n"; continue; }
        g.c += "    /* " + a.pin + " : " + a.function + " */\n";
        char buf[128];
        std::snprintf(buf, sizeof buf, "    gpio_reset_pin((gpio_num_t)%d);\n", gpio);
        g.c += buf;
        const std::string mode = mode_for(a);
        if (mode == "output") {
            std::snprintf(buf, sizeof buf, "    gpio_set_direction((gpio_num_t)%d, GPIO_MODE_OUTPUT);\n", gpio);
            g.c += buf;
        } else if (mode == "input" || mode == "analog") {
            std::snprintf(buf, sizeof buf, "    gpio_set_direction((gpio_num_t)%d, GPIO_MODE_INPUT);\n", gpio);
            g.c += buf;
        }
        if (lower(a.pull) == "up") {
            std::snprintf(buf, sizeof buf, "    gpio_pullup_en((gpio_num_t)%d);\n", gpio); g.c += buf;
        } else if (lower(a.pull) == "down") {
            std::snprintf(buf, sizeof buf, "    gpio_pulldown_en((gpio_num_t)%d);\n", gpio); g.c += buf;
        }
        const std::string f = fn_upper(a.function);
        if (f.find("UART") != std::string::npos || f.find("SPI") != std::string::npos || f.find("I2C") != std::string::npos || f.find("ADC") != std::string::npos || f.find("PWM") != std::string::npos || f.find("TOUCH") != std::string::npos) {
            g.c += "    /* NOTE: " + a.function + " on " + a.pin + " needs peripheral driver config. */\n";
        }
    }
    if (p.pins.empty()) g.c += "    /* No pin assignments. */\n";
    g.c += "#else\n";
    if (!p.pins.empty()) g.c += "#error Add esp_driver_gpio to component requirements\n";
    g.c += "#endif\n";
    g.c += "}\n";
}

static bool is_milandr(const target::Target& t) {
    const std::string id = lower(t.name);
    const std::string fam = lower(t.family);
    const std::string v = lower(t.vendor);
    return id.find("k1986") != std::string::npos || id.find("mdr") != std::string::npos ||
           fam.find("1986") != std::string::npos || fam.find("mdr") != std::string::npos ||
           v.find("milandr") != std::string::npos;
}

static bool is_mcs51(const target::Target& t) {
    const std::string core = lower(t.core);
    const std::string id = lower(t.name);
    return core == "mcs51" || core.find("mcs-51") != std::string::npos || core.find("8051") != std::string::npos ||
           id.find("k1830") != std::string::npos;
}

static bool is_mdr_ve9x(const target::Target& t) {
    const std::string id = lower(t.name);
    const std::string fam = lower(t.family);
    return id.find("k1986ve9") != std::string::npos || id.find("1986ve9") != std::string::npos ||
           fam.find("k1986ve9") != std::string::npos || fam.find("1986be9") != std::string::npos ||
           id.find("ve92") != std::string::npos || id.find("ve91") != std::string::npos ||
           id.find("ve93") != std::string::npos || id.find("ve94") != std::string::npos;
}

void gen_mdr(GenCtx& g, const target::Target& t, const Pinout& p) {
    gen_common_c_preamble(g, t, p);
    const bool ve9x = is_mdr_ve9x(t);
    if (ve9x) {
        g.c += "/* Milandr K1986VE9x (MDR32F9Qx): generated GPIO init.\n";
        g.c += " * Peripheral FUNC (main/alt/remap) depends on datasheet mapping; TODOs mark it. */\n";
        g.c += "#if __has_include(\"MDR32Fx.h\")\n#include \"MDR32Fx.h\"\n";
        g.c += "#elif __has_include(\"MDR32F9Qx_config.h\")\n#include \"MDR32F9Qx_config.h\"\n";
        g.c += "#include \"MDR32F9Qx_port.h\"\n#include \"MDR32F9Qx_rst_clk.h\"\n#endif\n\n";
    } else {
        g.c += "/* Milandr MDR32: safe starter config. Adjust to your SDK. */\n\n";
    }
    g.c += "void pin_config_init(void) {\n";
    if (p.pins.empty()) { g.c += "    /* No pin assignments. */\n}\n"; return; }

    // group by port
    std::map<std::string, std::vector<const PinAssignment*>> by_port;
    for (const PinAssignment& a : p.pins) {
        const target::Pin* def = find_pin(t, a.pin);
        std::string port = def ? port_of(*def) : port_of(target::Pin{a.pin, "", -1, {}, -1, false, {}});
        if (port.empty()) port = "?";
        by_port[port].push_back(&a);
    }

    if (ve9x) {
        g.c += "    /* Enable port clocks (adjust mask for your SPL version). */\n";
        for (auto& kv : by_port) {
            if (kv.first == "?") continue;
            g.c += "    MDR_RST_CLK->PER_CLOCK |= (1UL << (RST_CLK_PCLK_PORT" + kv.first + "_Pos));\n";
        }
        g.c += "\n";
        for (auto& kv : by_port) {
            if (kv.first == "?") continue;
            g.c += "    /* PORT" + kv.first + " */\n";
            for (const PinAssignment* ap : kv.second) {
                const PinAssignment& a = *ap;
                const target::Pin* def = find_pin(t, a.pin);
                int bit = def ? index_of(*def) : index_of(target::Pin{a.pin, "", -1, {}, -1, false, {}});
                if (bit < 0) { g.c += "    /* " + a.pin + ": bad pin index */\n"; continue; }
                const std::string b = std::to_string(bit);
                const std::string P = "MDR_PORT" + kv.first + "->";
                const std::string f = fn_upper(a.function);
                const std::string mode = lower(a.mode);
                g.c += "    /* " + a.pin + " = " + (a.function.empty() ? "unused" : a.function);
                if (!a.mode.empty()) g.c += ", mode=" + a.mode;
                if (!a.pull.empty()) g.c += ", pull=" + a.pull;
                if (!a.label.empty()) g.c += ", label=" + a.label;
                g.c += " */\n";

                bool is_gpio = a.function.empty() || f == "GPIO_INPUT" || f == "GPIO_OUTPUT" || f == "INPUT" || f == "OUTPUT" || f == "GPIO";
                bool is_out = mode == "output" || is_output_fn(a.function);
                bool is_in = mode == "input" || is_input_fn(a.function);
                if (is_gpio || is_out || is_in) {
                    g.c += "    " + P + "ANALOG |= (1U << " + b + ");\n";
                    g.c += "    " + P + "FUNC &= ~(3U << (" + b + "*2)); /* port */\n";
                    if (is_out) g.c += "    " + P + "OE |= (1U << " + b + ");\n";
                    else g.c += "    " + P + "OE &= ~(1U << " + b + ");\n";
                    g.c += "    " + P + "PWR = (" + P + "PWR & ~(3U << (" + b + "*2))) | (2U << (" + b + "*2)); /* slow */\n";
                    if (lower(a.pull) == "up") g.c += "    " + P + "PULL = (" + P + "PULL & ~(3U << (" + b + "*2))) | (2U << (" + b + "*2)); /* pull-up */\n";
                    else if (lower(a.pull) == "down") g.c += "    " + P + "PULL = (" + P + "PULL & ~(3U << (" + b + "*2))) | (1U << (" + b + "*2)); /* pull-down */\n";
                    if (is_out) g.c += "    " + P + "RXTX &= ~(1U << " + b + ");\n";
                } else {
                    // Peripheral: emit safe default + TODO for FUNC mux.
                    g.c += "    " + P + "ANALOG |= (1U << " + b + "); /* digital (set 0 for ADC) */\n";
                    g.c += "    /* TODO: set FUNC for " + a.function + " (main/alt/remap per datasheet) and PWR/OE/PULL. */\n";
                }
            }
        }
    } else {
        g.c += "    /* Pin assignments (from pinout.json): */\n";
        for (const PinAssignment& a : p.pins) {
            const target::Pin* def = find_pin(t, a.pin);
            std::string port = def ? port_of(*def) : port_of(target::Pin{a.pin, "", -1, {}, -1, false, {}});
            int bit = def ? index_of(*def) : index_of(target::Pin{a.pin, "", -1, {}, -1, false, {}});
            g.c += "    /* " + a.pin;
            if (!port.empty() && bit >= 0) g.c += " (PORT" + port + ", bit " + std::to_string(bit) + ")";
            g.c += " = " + (a.function.empty() ? "unused" : a.function);
            if (!a.mode.empty()) g.c += ", mode=" + a.mode;
            if (!a.pull.empty()) g.c += ", pull=" + a.pull;
            if (!a.label.empty()) g.c += ", label=" + a.label;
            g.c += " */\n";
        }
        g.c += "    /* TODO: configure MDR_PORTx registers per SDK/datasheet. */\n";
    }
    g.c += "}\n";
}

void gen_mcs51(GenCtx& g, const target::Target& t, const Pinout& p) {
    gen_common_c_preamble(g, t, p);
    std::map<int, bool> bits;
    for (const auto& a : p.pins) {
        const auto fn = fn_upper(a.function);
        if (!fn.empty() && fn != "INPUT" && fn != "OUTPUT" && fn.rfind("GPIO", 0) != 0) continue;
        const auto mode = mode_for(a);
        if (mode != "input" && mode != "output") continue;
        const auto& n = a.pin;
        if (n.size() != 4 || n[0] != 'P' || n[1] < '0' || n[1] > '3' ||
            n[2] != '.' || n[3] < '0' || n[3] > '7') continue;
        const int address = 0x80 + (n[1] - '0') * 16 + n[3] - '0';
        bits[address] = mode == "input" || lower(a.pull) == "up";
    }
    for (const auto& bit : bits) {
        const auto addr = std::to_string(bit.first);
        g.c += "__sbit __at (" + addr + ") glitch_pin_" + addr + ";\n";
    }
    g.c += "\nvoid pin_config_init(void) {\n";
    for (const auto& bit : bits)
        g.c += "    glitch_pin_" + std::to_string(bit.first) + (bit.second ? " = 1;\n" : " = 0;\n");
    g.c += "}\n";
}

bool gpio_function(const PinAssignment& a) {
    const auto f = fn_upper(a.function);
    return f.empty() || f == "GPIO" || f == "GPIO_INPUT" || f == "GPIO_OUTPUT";
}

const Route* route_for(const target::Target& t, const PinAssignment& a) {
    for (const auto& r : routes(t)) {
        const auto* def = find_pin(t, a.pin);
        if (!def || def->port != "B" || def->name != "B" + std::to_string(def->index)) continue;
        if ((def->name == r.tx && fn_upper(a.function) == r.name + "_TX") ||
            (def->name == r.rx && fn_upper(a.function) == r.name + "_RX")) return &r;
    }
    return nullptr;
}

void gen_uart(GenCtx& g, const std::string& uart, const std::string& baud) {
    g.c += "    { /* " + uart + ", 8N1 */\n"
           "        SystemCoreClockUpdate();\n"
           "        const uint32_t baud = " + baud + "UL;\n"
           "        const uint32_t divisor = (uint32_t)((4ULL * SystemCoreClock + baud / 2) / baud);\n"
           "        uint32_t source;\n"
           "        switch (RCU->SYSCLKSTAT_bit.SYSSTAT) {\n";
    for (const std::string src : {"OSICLK","OSECLK","PLLCLK","PLLDIVCLK"})
        g.c += "        case RCU_SYSCLKSTAT_SYSSTAT_" + src + ": source = RCU_UARTCFG_UARTCFG_CLKSEL_" + src + "; break;\n";
    g.c += "        default: return;\n"
           "        }\n"
           "        if (divisor < 64UL || divisor > 0x3FFFFFUL) return;\n"
           "        RCU->UARTCFG[" + uart + "_Num].UARTCFG = (source << RCU_UARTCFG_UARTCFG_CLKSEL_Pos) |\n"
           "            RCU_UARTCFG_UARTCFG_CLKEN_Msk | RCU_UARTCFG_UARTCFG_RSTDIS_Msk;\n"
           "        " + uart + "->CR = 0;\n"
           "        " + uart + "->IBRD = divisor >> 6;\n"
           "        " + uart + "->FBRD = divisor & 63UL;\n"
           "        " + uart + "->LCRH = UART_LCRH_FEN_Msk | UART_LCRH_WLEN_Msk;\n"
           "        " + uart + "->CR = UART_CR_UARTEN_Msk | UART_CR_TXE_Msk | UART_CR_RXE_Msk;\n"
           "    }\n";
}

void gen_vk035(GenCtx& g, const target::Target& t, const Pinout& p) {
    gen_common_c_preamble(g, t, p);
    g.c += "#include \"K1921VK035.h\"\n\nvoid pin_config_init(void) {\n";
    std::set<std::string> enabled;
    std::map<std::string,std::string> uarts;
    for (const auto& a : p.pins) {
        const auto* def = find_pin(t, a.pin);
        const auto port = def->port;
        const auto gp = "GPIO" + port;
        if (enabled.insert(port).second) {
            g.c += "    RCU->HCLKCFG |= RCU_HCLKCFG_" + gp + "EN_Msk;\n";
            g.c += "    RCU->HRSTCFG |= RCU_HRSTCFG_" + gp + "EN_Msk;\n";
        }
        const auto idx = std::to_string(def->index);
        const auto bit = " (1UL << " + idx + ");\n";
        const auto reg = "    " + gp + "->";
        const auto field = [&](const std::string& name, const std::string& value) {
            const auto prefix = "GPIO_" + name + "_PIN" + idx;
            g.c += reg + name + " = (" + gp + "->" + name + " & ~" + prefix + "_Msk) | ((uint32_t)"
                 + prefix + "_" + value + " << " + prefix + "_Pos);\n";
        };
        g.c += reg + "OUTENCLR =" + bit;
        if (const auto* route = route_for(t, a)) {
            if ((route->name == "UART0" || route->name == "CAN1") && enabled.insert("QEP").second)
                g.c += "    SIU->REMAPAF &= ~SIU_REMAPAF_QEPEN_Msk;\n";
            if (!a.baud.empty()) uarts[route->name] = a.baud;
            field("INMODE", "Schmitt");
            field("OUTMODE", "PP");
            g.c += reg + "ALTFUNCSET =" + bit;
            g.c += reg + "DENSET =" + bit;
            continue;
        }
        g.c += reg + "ALTFUNCCLR =" + bit;
        if (!output_mode(a)) field("INMODE", "Schmitt");
        field("PULLMODE", a.pull == "up" ? "PU" : a.pull == "down" ? "PD" : "Disable");
        if (output_mode(a)) {
            field("OUTMODE", a.drive == "od" ? "OD" : a.drive == "os" ? "OS" : "PP");
            if (!a.initial.empty()) g.c += reg + (a.initial == "high" ? "DATAOUTSET =" : "DATAOUTCLR =") + bit;
        }
        g.c += reg + "DENSET =" + bit;
        if (output_mode(a)) g.c += reg + "OUTENSET =" + bit;
    }
    for (const auto& uart : uarts) gen_uart(g, uart.first, uart.second);
    g.c += "}\n";
}

void gen_generic(GenCtx& g, const target::Target& t, const Pinout& p) {
    gen_common_c_preamble(g, t, p);
    g.c += "void pin_config_init(void) {\n";
    g.c += "    /* TODO: automatic GPIO init is not implemented for target '" + t.name + "'.\n";
    g.c += "     * Pin assignments are listed above; apply them in your platform init code.\n";
    g.c += "     */\n";
    g.c += "    (void)0;\n";
    g.c += "}\n";
}

// Check both outputs before replacing either. Use the same conflict detection as the editor.
bool publish(const fs::path& base, const GenCtx& g, std::string& error) {
    std::error_code ec;
    const auto src = base / "src";
    const auto generated = src / "generated";
    const bool legacy = fs::exists(src / "pin_config.c", ec);
    if (legacy && fs::exists(generated / "pin_config.c", ec)) {
        error = "В проекте две реализации pin_config.c";
        return false;
    }
    const auto dir = !legacy && fs::is_directory(generated, ec) ? generated : src;
    const auto history = base / ".glitch" / "generated";
    struct Change {
        fs::path file;
        std::string text;
        editor_files::Contents before;
    };
    Change changes[] = {{dir / "pin_config.c", g.c, {}}, {base / "include/pin_config.h", g.h, {}},
                        {history / "pin_config.c", g.c, {}}, {history / "pin_config.h", g.h, {}}};
    for (auto& item : changes) {
        for (auto part = item.file; part != base && !part.empty() && part != part.parent_path(); part = part.parent_path()) {
            if (fs::is_symlink(part, ec)) { error = "Ссылка в пути генерации: " + part.u8string(); return false; }
        }
        fs::create_directories(item.file.parent_path(), ec);
        if (ec) { error = ec.message(); return false; }
        if (!editor_files::read(item.file.u8string(), item.before, error)) return false;
    }
    for (int i = 0; i < 2; ++i) {
        const auto& out = changes[i];
        if (out.before && *out.before != out.text && out.before != changes[i+2].before) {
            error = "Сохраните ручные правки отдельно и переместите файл перед генерацией: " + out.file.u8string();
            return false;
        }
    }
    for (int i = 0; i < 4; ++i) {
        auto& item = changes[i];
        if (item.before == item.text) continue;
        if (editor_files::save(item.file.u8string(), item.text, item.before, error)) continue;
        error = item.file.u8string() + ": " + error;
        for (int j = i-1; j >= 0; --j) {
            auto& prev = changes[j];
            if (prev.before == prev.text) continue;
            std::string reason;
            if (prev.before) {
                if (!editor_files::save(prev.file.u8string(), *prev.before, prev.text, reason)) error += "; " + reason;
            } else {
                editor_files::Contents current;
                if (editor_files::read(prev.file.u8string(), current, reason) && current == prev.text)
                    fs::remove(prev.file, ec);
            }
        }
        return false;
    }
    return true;
}

} // namespace

Profile profile(const target::Target& t) {
    if (lower(t.mcu) == "k1921vk035" || lower(t.name) == "k1921vk035") return Profile::VK035;
    if (is_stm32f1(t)) return Profile::STM32F1;
    if (is_stm32f4(t)) return Profile::STM32F4;
    return Profile::Generic;
}

const std::vector<Route>& routes(const target::Target& t) {
    static const std::vector<Route> empty;
    static const std::vector<Route> vk = {{"UART0","B10","B11"},{"UART1","B8","B9"},
                                          {"CAN0","B15","B14"},{"CAN1","B13","B12"}};
    return profile(t) == Profile::VK035 ? vk : empty;
}

bool assign_route(const target::Target& t, Pinout& p, const std::string& name, std::string& error) {
    const auto& choices = routes(t);
    const auto route = std::find_if(choices.begin(), choices.end(), [&](const Route& r){ return r.name == name; });
    if (route == choices.end()) { error = "Нет маршрута " + name; return false; }
    Pinout next = p;
    for (const auto& pad : {route->tx, route->rx}) {
        const auto fn = name + (pad == route->tx ? "_TX" : "_RX");
        const auto* def = find_pin(t, pad);
        if (!def || !has_function(*def, fn)) { error = pad + ": нет " + fn; return false; }
        auto it = std::find_if(next.pins.begin(), next.pins.end(), [&](const auto& a){return lower(a.pin)==lower(pad);});
        if (it == next.pins.end()) { next.pins.emplace_back(); it = next.pins.end()-1; it->pin = pad; }
        if (fn_upper(it->function) == fn) continue;
        if (it->locked || !it->function.empty() || !it->mode.empty() || !it->label.empty() ||
            (!it->pull.empty() && it->pull != "none") || !it->drive.empty() || !it->initial.empty() || !it->speed.empty() || !it->baud.empty()) {
            error = pad + " занят. Для " + fn + " освободите вывод клавишей Delete";
            return false;
        }
        it->function = fn;
        if (pad == route->tx && name.rfind("UART",0)==0) it->baud = "115200";
    }
    Pinout pair;
    for (const auto& a : next.pins)
        if (lower(a.pin) == lower(route->tx) || lower(a.pin) == lower(route->rx))
            pair.pins.push_back(a);
    const auto issues = validate(t, pair);
    if (!issues.empty()) {
        error = format_issues(issues) + " (Delete для сброса)";
        return false;
    }
    p = std::move(next);
    return true;
}

bool output_mode(const PinAssignment& a) { return mode_for(a) == "output"; }

bool input_only(const target::Pin& pin) {
    return pin.input_only || (has_function(pin, "GPIO_Input") && !has_function(pin, "GPIO_Output"));
}

bool load(const std::string& path, Pinout& out, std::string& error,
          std::optional<std::string>* snapshot) {
    editor_files::Contents bytes;
    if (!editor_files::read(path, bytes, error)) return false;
    if (!bytes) { error = "нет файла: " + path; return false; }
    json::Value root;
    if (!json::parse(*bytes, root, error)) { error = path + ": " + error; return false; }
    using Type = json::Value::Type;
    using Schema = std::map<std::string, Type>;
    auto valid = [](const json::Value& obj, const Schema& fields) {
        if (obj.type != Type::Object) return false;
        std::set<std::string> seen;
        for (std::size_t i = 0; i < obj.keys.size(); ++i) {
            const auto field = fields.find(obj.keys[i]);
            if (field == fields.end() || field->second != obj.items[i].type ||
                !seen.insert(obj.keys[i]).second) return false;
        }
        return true;
    };
    const auto* pins = root.find("pins");
    if (!pins || !valid(root, {{"target", Type::String}, {"pins", Type::Array}})) {
        error = "Неизвестный формат pinout.json: " + path;
        return false;
    }
    const Schema fields = {{"pin", Type::String}, {"function", Type::String}, {"mode", Type::String},
                           {"speed", Type::String}, {"pull", Type::String}, {"label", Type::String},
                           {"locked", Type::Bool}, {"drive", Type::String}, {"initial", Type::String}, {"baud", Type::String}};
    Pinout p;
    p.target = root.text("target");
    std::set<std::string> names;
    for (const auto& item : pins->items) {
        const auto name = item.text("pin");
        if (!valid(item, fields) || name.empty() || !names.insert(lower(name)).second) {
            error = "Некорректная или повторная запись pins №" + std::to_string(p.pins.size() + 1);
            return false;
        }
        const auto* locked = item.find("locked");
        p.pins.push_back({name, item.text("function"), item.text("mode"), item.text("pull"),
                          item.text("speed"), item.text("label"), locked && locked->boolean, item.text("drive"), item.text("initial"), item.text("baud")});
    }
    if (snapshot) *snapshot = bytes;
    out = p;
    return true;
}

bool save(const std::string& path, const Pinout& p, std::string& error,
          std::optional<std::string>* snapshot) {
    std::error_code ec;
    if (fs::is_symlink(fs::u8path(path), ec)) { error = "Ссылка вместо pinout.json"; return false; }
    const auto parent = fs::u8path(path).parent_path();
    if (!parent.empty()) fs::create_directories(parent, ec);
    if (ec) { error = ec.message(); return false; }
    editor_files::Contents before;
    if (snapshot) before = *snapshot;
    else if (!editor_files::read(path, before, error)) return false;
    std::ostringstream out;
    write_json(path, p, out);
    if (!editor_files::save(path, out.str(), before, error)) return false;
    if (snapshot) *snapshot = out.str();
    return true;
}

std::vector<Issue> validate(const target::Target& t, const Pinout& p) {
    std::vector<Issue> issues;
    std::set<std::string> seen_pins;
    std::set<std::string> seen_funcs;
    std::map<int, std::string> exti;
    std::map<std::string, int> routed;
    const auto model = profile(t);
    for (const PinAssignment& a : p.pins) {
        const std::string key = lower(a.pin);
        if (!seen_pins.insert(key).second) {
            issues.push_back(Issue{a.pin, "пин назначен дважды"});
            continue;
        }
        const target::Pin* def = find_pin(t, a.pin);
        if (!def) {
            if (!t.pins.empty() || model == Profile::VK035) issues.push_back(Issue{a.pin, "неизвестный пин для цели " + t.name});
            continue;
        }
        if (a.function.empty() && a.mode.empty() && (a.pull.empty() || a.pull == "none")) continue;
        if (input_only(*def) && (output_mode(a) || fn_upper(a.function) == "GPIO_OUTPUT"))
            issues.push_back({a.pin, "вывод доступен только для входа"});
        if (is_esp(t) && input_only(*def) && (lower(a.pull) == "up" || lower(a.pull) == "down") &&
            (t.name == "esp32" || t.idf_target == "esp32") && def->index >= 34)
            issues.push_back({a.pin, "для этого входа нужна внешняя подтяжка"});
        if ((model == Profile::STM32F1 || model == Profile::STM32F4) &&
            fn_upper(a.function) == "EXTI" && def->index >= 0) {
            const auto inserted = exti.emplace(def->index, a.pin);
            if (!inserted.second)
                issues.push_back({a.pin, "EXTI" + std::to_string(def->index) + " уже занята " + inserted.first->second});
        }
        if ((fn_upper(a.function) == "GPIO_INPUT" && mode_for(a) != "input") ||
            (fn_upper(a.function) == "GPIO_OUTPUT" && !output_mode(a)))
            issues.push_back({a.pin, "режим не соответствует направлению GPIO"});
        if (model == Profile::VK035) {
            if (const auto* route = route_for(t, a)) {
                ++routed[route->name];
                if ((!a.mode.empty() && a.mode != "af") || (!a.pull.empty() && a.pull != "none") ||
                    !a.drive.empty() || !a.initial.empty())
                    issues.push_back({a.pin, "для маршрута сбросьте параметры GPIO"});
                if (!a.baud.empty() && (route->name.rfind("UART",0) != 0 || def->name != route->tx ||
                    (a.baud != "9600" && a.baud != "38400" && a.baud != "57600" && a.baud != "115200")))
                    issues.push_back({a.pin, "недопустимая скорость UART"});
            } else if ((def->port != "A" && def->port != "B") || def->index < 0 || def->index > 15 ||
                !gpio_function(a) || (!output_mode(a) && mode_for(a) != "input"))
                issues.push_back({a.pin, "К1921ВК035: генерация доступна для GPIO, UART и выводов CAN"});
            if ((!a.drive.empty() && a.drive != "pp" && a.drive != "od" && a.drive != "os") ||
                (!a.initial.empty() && a.initial != "high" && a.initial != "low") ||
                (!a.pull.empty() && a.pull != "up" && a.pull != "down" && a.pull != "none"))
                issues.push_back({a.pin, "неизвестные параметры GPIO"});
        }
        if (!a.function.empty() && !has_function(*def, a.function)) {
            issues.push_back(Issue{a.pin, "функция '" + a.function + "' не поддерживается пином " + def->name});
        }
        const std::string f = fn_upper(a.function);
        const std::string mode = lower(a.mode);
        if (is_analog_fn(a.function) && !mode.empty() && mode != "analog" && mode != "input") {
            issues.push_back(Issue{a.pin, "функция '" + a.function + "' обычно требует mode=analog"});
        }
        if (mode == "analog" && !a.function.empty() && !is_analog_fn(a.function) && f.find("GPIO") == std::string::npos) {
            issues.push_back(Issue{a.pin, "mode=analog не соответствует функции '" + a.function + "'"});
        }
        if ((f.find("USB_D") != std::string::npos || f == "USB") && !mode.empty() && mode != "af" && mode != "analog" && mode != "input") {
            issues.push_back(Issue{a.pin, "USB-пин обычно требует mode=af/analog"});
        }
        // Conflict: same concrete peripheral function instance assigned twice (e.g. UART1_TX).
        // Generic GPIO/ADC/EXTI/PWM may appear many times.
        const bool instance_specific =
            f.find("UART") != std::string::npos || f.find("USART") != std::string::npos ||
            f.find("SPI") != std::string::npos || f.find("SSP") != std::string::npos ||
            f.find("I2C") != std::string::npos || f.find("I2S") != std::string::npos ||
            f.find("CAN") != std::string::npos || f == "USB" || f == "USB_DM" || f == "USB_DP" ||
            f == "SWDIO" || f == "SWCLK" || f == "SWO" || f == "JTMS" || f == "JTCK";
        if (instance_specific && !f.empty()) {
            if (!seen_funcs.insert(f).second) {
                issues.push_back(Issue{a.pin, "конфликт ресурса: функция " + a.function + " уже назначена"});
            }
        }
    }
    for (const auto& route : routes(t)) {
        if (routed[route.name] == 1)
            issues.push_back({route.name, "нужна пара TX " + route.tx + " и RX " + route.rx});
    }
    return issues;
}

std::string format_issues(const std::vector<Issue>& issues) {
    std::string out;
    for (std::size_t i = 0; i < issues.size(); ++i) {
        if (i) out += "; ";
        out += issues[i].pin + ": " + issues[i].message;
    }
    return out;
}

bool generate(const target::Target& t, const Pinout& assignments, const std::string& project_dir, std::string& error) {
    // The configuration window also supplies blank rows for every unused pin.
    Pinout p = assignments;
    p.pins.erase(std::remove_if(p.pins.begin(), p.pins.end(), [](const PinAssignment& a) {
        return a.function.empty() && a.mode.empty() && (a.pull.empty() || a.pull == "none");
    }), p.pins.end());
    if (profile(t) != Profile::Generic || is_esp(t)) {
        const auto issues = validate(t, p);
        if (!issues.empty()) { error = format_issues(issues); return false; }
    }
    GenCtx g;
    gen_header(g, t, p);
    if (profile(t) == Profile::VK035) gen_vk035(g, t, p);
    else if (is_avr(t)) gen_avr(g, t, p);
    else if (is_stm32f1(t)) gen_stm32f1(g, t, p);
    else if (is_stm32f4(t)) gen_stm32f4(g, t, p);
    else if (is_esp(t)) gen_esp(g, t, p);
    else if (is_milandr(t)) gen_mdr(g, t, p);
    else if (is_mcs51(t)) gen_mcs51(g, t, p);
    else gen_generic(g, t, p);

    return publish(fs::u8path(project_dir), g, error);
}

} // namespace pinout
