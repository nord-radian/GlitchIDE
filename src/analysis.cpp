#include "analysis.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>

namespace fs = std::filesystem;

namespace analysis {

namespace {

constexpr std::uint32_t kShtSymtab = 2;
constexpr std::uint32_t kShtNobits = 8;
constexpr std::uint32_t kShfWrite = 0x1;
constexpr std::uint32_t kShfAlloc = 0x2;
constexpr std::uint32_t kShfExec = 0x4;
constexpr std::uint32_t kPtLoad = 1;
constexpr unsigned kSttObject = 1;
constexpr unsigned kSttFunc = 2;

struct Image {
    std::vector<unsigned char> bytes;

    bool in(std::uint64_t off, std::uint64_t n) const {
        return off <= bytes.size() && n <= bytes.size() - off;
    }
    std::uint32_t u32(std::uint64_t off) const {
        return bytes[off] | (bytes[off + 1] << 8) | (bytes[off + 2] << 16)
            | (static_cast<std::uint32_t>(bytes[off + 3]) << 24);
    }
    std::uint16_t u16(std::uint64_t off) const {
        return static_cast<std::uint16_t>(bytes[off] | (bytes[off + 1] << 8));
    }
    std::string cstr(std::uint64_t off) const {
        std::string s;
        for (std::uint64_t i = off; i < bytes.size() && bytes[i] != 0; ++i) s += static_cast<char>(bytes[i]);
        return s;
    }
};

bool is_file(const std::string& path) {
    std::error_code ec;
    return fs::is_regular_file(fs::u8path(path), ec);
}

std::string read_text(const std::string& path) {
    std::ifstream in(fs::u8path(path), std::ios::binary);
    if (!in) return {};
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

bool read_image(const std::string& path, Image& img, std::string& error) {
    std::ifstream in(fs::u8path(path), std::ios::binary);
    if (!in) {
        error = "нет файла " + path;
        return false;
    }
    img.bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    if (img.bytes.size() < 52 || img.bytes[0] != 0x7F || img.bytes[1] != 'E' || img.bytes[2] != 'L' || img.bytes[3] != 'F') {
        error = path + " не ELF-файл";
        return false;
    }
    if (img.bytes[4] != 1 || img.bytes[5] != 1) {
        error = "поддерживается только ELF32 little-endian (ARM Cortex-M)";
        return false;
    }
    return true;
}

bool in_region(const Region& r, std::uint64_t addr) {
    return r.length > 0 && addr >= r.origin && addr < r.origin + r.length;
}

// Name of an object as the map shows it: the part after obj/ for our own build output,
// otherwise the file name.
std::string object_label(const std::string& path) {
    std::string p = path;
    std::replace(p.begin(), p.end(), '\\', '/');
    const auto obj = p.rfind("/obj/");
    if (obj != std::string::npos) return p.substr(obj + 5);
    const auto slash = p.rfind('/');
    return slash == std::string::npos ? p : p.substr(slash + 1);
}

bool is_hex(const std::string& s) {
    if (s.empty()) return false;
    for (char c : s) {
        if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
    }
    return true;
}

bool hex_token(const std::string& s, std::uint64_t& value) {
    if (s.size() < 3 || s[0] != '0' || (s[1] != 'x' && s[1] != 'X')) return false;
    const std::string digits = s.substr(2);
    if (!is_hex(digits)) return false;
    value = std::strtoull(digits.c_str(), nullptr, 16);
    return true;
}

bool number_token(const std::string& s, double& value) {
    char* end = nullptr;
    value = std::strtod(s.c_str(), &end);
    return end != s.c_str() && *end == '\0';
}

bool unit_factor(const std::string& unit, double& factor) {
    if (unit == "B") factor = 1.0;
    else if (unit == "KB") factor = 1024.0;
    else if (unit == "MB") factor = 1024.0 * 1024.0;
    else return false;
    return true;
}

bool regular_section_name(const std::string& name) {
    return !(name.rfind(".debug", 0) == 0 || name.rfind(".comment", 0) == 0
             || name.rfind(".ARM.attributes", 0) == 0 || name.rfind(".gnu", 0) == 0);
}

Kind kind_of_output(const std::string& name) {
    auto starts = [&name](const char* p) { return name.rfind(p, 0) == 0; };
    if (starts(".text") || starts(".init") || starts(".fini") || starts(".vectors") || starts(".isr_vector")
        || starts(".ramfunc")) {
        return Kind::Code;
    }
    if (starts(".rodata") || starts(".glue") || starts(".vfp11") || starts(".v4_bx") || starts(".iplt")
        || starts(".igot") || starts(".copy.table") || starts(".zero.table") || starts(".ARM")) {
        return Kind::ReadOnly;
    }
    if (starts(".data") || starts(".rel")) return Kind::Data;
    if (starts(".bss") || starts(".noinit")) return Kind::Bss;
    return Kind::Other;
}

void add_object_size(std::map<std::string, ObjectUse>& uses, const std::string& section,
                     const std::string& object, std::uint64_t size) {
    ObjectUse& use = uses[object];
    use.object = object;
    const bool flash_section = section.rfind(".text", 0) == 0 || section.rfind(".rodata", 0) == 0
        || section.rfind(".ARM", 0) == 0 || section.rfind(".init", 0) == 0 || section.rfind(".fini", 0) == 0
        || section.rfind(".vectors", 0) == 0 || section.rfind(".isr_vector", 0) == 0 || section.rfind(".data", 0) == 0;
    const bool ram_section = section.rfind(".data", 0) == 0 || section.rfind(".bss", 0) == 0
        || section.rfind(".noinit", 0) == 0;
    if (flash_section) use.flash += size;
    if (ram_section) use.ram += size;
}

// Bytes a region holds according to the program headers of the ELF file.
std::vector<std::uint64_t> elf_region_usage(const Image& img, const std::vector<Region>& regions) {
    std::vector<std::uint64_t> used(regions.size(), 0);
    const std::uint64_t phoff = img.u32(0x1C);
    const std::uint16_t phentsize = img.u16(0x2A);
    const std::uint16_t phnum = img.u16(0x2C);
    if (phnum == 0 || phentsize < 32 || !img.in(phoff, static_cast<std::uint64_t>(phnum) * phentsize)) return used;
    for (std::uint16_t i = 0; i < phnum; ++i) {
        const std::uint64_t ph = phoff + static_cast<std::uint64_t>(i) * phentsize;
        if (img.u32(ph) != kPtLoad) continue;
        const std::uint64_t filesz = img.u32(ph + 16);
        const std::uint64_t vaddr = img.u32(ph + 8);
        const std::uint64_t paddr = img.u32(ph + 12);
        const std::uint64_t memsz = img.u32(ph + 20);
        for (std::size_t r = 0; r < regions.size(); ++r) {
            if (in_region(regions[r], vaddr)) used[r] += memsz;
            else if (in_region(regions[r], paddr)) used[r] += filesz;
        }
    }
    return used;
}

std::vector<Section> elf_sections(const Image& img) {
    std::vector<Section> out;
    const std::uint64_t shoff = img.u32(0x20);
    const std::uint16_t shentsize = img.u16(0x2E);
    const std::uint16_t shnum = img.u16(0x30);
    const std::uint16_t shstrndx = img.u16(0x32);
    if (shentsize < 40 || !img.in(shoff, static_cast<std::uint64_t>(shnum) * shentsize)) return out;
    const std::uint64_t names_off = img.u32(shoff + static_cast<std::uint64_t>(shstrndx) * shentsize + 16);
    for (std::uint16_t i = 0; i < shnum; ++i) {
        const std::uint64_t sh = shoff + static_cast<std::uint64_t>(i) * shentsize;
        const std::uint32_t type = img.u32(sh + 4);
        const std::uint32_t flags = img.u32(sh + 8);
        const std::uint64_t addr = img.u32(sh + 12);
        const std::uint64_t size = img.u32(sh + 20);
        const std::string name = img.cstr(names_off + img.u32(sh));
        if (!(flags & kShfAlloc) || size == 0 || name.empty()) continue;
        Section s;
        s.name = name;
        s.addr = addr;
        s.size = size;
        if (flags & kShfExec) s.kind = Kind::Code;
        else if (flags & kShfWrite) s.kind = type == kShtNobits ? Kind::Bss : Kind::Data;
        else s.kind = Kind::ReadOnly;
        out.push_back(s);
    }
    return out;
}

std::vector<Symbol> elf_symbols(const Image& img) {
    std::vector<Symbol> out;
    const std::uint64_t shoff = img.u32(0x20);
    const std::uint16_t shentsize = img.u16(0x2E);
    const std::uint16_t shnum = img.u16(0x30);
    if (shentsize < 40 || !img.in(shoff, static_cast<std::uint64_t>(shnum) * shentsize)) return out;
    for (std::uint16_t i = 0; i < shnum; ++i) {
        const std::uint64_t sh = shoff + static_cast<std::uint64_t>(i) * shentsize;
        if (img.u32(sh + 4) != kShtSymtab) continue;
        const std::uint64_t sym_off = img.u32(sh + 16);
        const std::uint64_t sym_size = img.u32(sh + 20);
        const std::uint32_t entsize = img.u32(sh + 36);
        const std::uint32_t link = img.u32(sh + 24);
        if (entsize < 16 || !img.in(sym_off, sym_size)) continue;
        const std::uint64_t str_off = img.u32(shoff + static_cast<std::uint64_t>(link) * shentsize + 16);
        for (std::uint64_t off = sym_off; off + 16 <= sym_off + sym_size; off += entsize) {
            const unsigned type = img.bytes[off + 12] & 0xF;
            const std::uint16_t shndx = img.u16(off + 14);
            const std::uint64_t size = img.u32(off + 8);
            if (shndx == 0 || size == 0 || (type != kSttFunc && type != kSttObject)) continue;
            Symbol s;
            s.name = img.cstr(str_off + img.u32(off));
            s.addr = img.u32(off + 4);
            s.size = size;
            s.code = type == kSttFunc;
            if (!s.name.empty()) out.push_back(s);
        }
    }
    return out;
}

} // namespace

std::vector<Usage> parse_usage(const std::vector<std::string>& lines) {
    std::vector<Usage> out;
    for (const std::string& raw : lines) {
        const auto colon = raw.find(':');
        if (colon == std::string::npos) continue;
        std::string name = raw.substr(0, colon);
        while (!name.empty() && name.front() == ' ') name.erase(0, 1);
        if (name.empty()) continue;
        bool plain = true;
        for (char c : name) plain = plain && (std::isalnum(static_cast<unsigned char>(c)) || c == '_');
        if (!plain) continue;

        std::istringstream rest(raw.substr(colon + 1));
        std::vector<std::string> t;
        std::string tok;
        while (rest >> tok) t.push_back(tok);
        if (t.size() < 4) continue;
        double used = 0.0, used_factor = 0.0, size = 0.0, size_factor = 0.0;
        if (!number_token(t[0], used) || !unit_factor(t[1], used_factor)) continue;
        if (!number_token(t[2], size) || !unit_factor(t[3], size_factor)) continue;
        Usage u;
        u.name = name;
        u.used = static_cast<std::uint64_t>(used * used_factor);
        u.size = static_cast<std::uint64_t>(size * size_factor);
        out.push_back(u);
    }
    return out;
}

std::vector<ObjectUse> parse_map_objects(const std::string& map_text) {
    std::map<std::string, ObjectUse> uses;
    std::istringstream in(map_text);
    std::string line;
    std::string pending; // section name printed alone on its line
    while (std::getline(in, line)) {
        std::istringstream words(line);
        std::vector<std::string> tokens;
        std::string tok;
        while (words >> tok) tokens.push_back(tok);

        const bool indented = !line.empty() && line[0] == ' ';
        if (indented && line.size() > 1 && line[1] == '.' && tokens.size() >= 4) {
            // " .text   0x08000000   0x3f0 path/file.o"
            std::uint64_t addr = 0, size = 0;
            if (hex_token(tokens[1], addr) && hex_token(tokens[2], size) && size > 0) {
                std::string object;
                for (std::size_t i = 3; i < tokens.size(); ++i) {
                    if (!object.empty()) object += ' ';
                    object += tokens[i];
                }
                add_object_size(uses, tokens[0], object_label(object), size);
            }
            pending.clear();
        } else if (indented && line.size() > 1 && line[1] == '.' && tokens.size() == 1) {
            // Section name alone; its address and size follow on the next line.
            pending = tokens[0];
        } else if (indented && !pending.empty() && tokens.size() >= 3) {
            // "                0x08000000   0x3f0 path/file.o"
            std::uint64_t addr = 0, size = 0;
            if (hex_token(tokens[0], addr) && hex_token(tokens[1], size) && size > 0) {
                std::string object;
                for (std::size_t i = 2; i < tokens.size(); ++i) {
                    if (!object.empty()) object += ' ';
                    object += tokens[i];
                }
                add_object_size(uses, pending, object_label(object), size);
            }
            pending.clear();
        } else {
            pending.clear();
        }
    }

    std::vector<ObjectUse> out;
    for (const auto& [name, use] : uses) {
        if (use.flash > 0 || use.ram > 0) out.push_back(use);
    }
    std::sort(out.begin(), out.end(), [](const ObjectUse& a, const ObjectUse& b) {
        return a.flash + a.ram != b.flash + b.ram ? a.flash + a.ram > b.flash + b.ram : a.object < b.object;
    });
    return out;
}

std::vector<Section> parse_map_sections(const std::string& map_text) {
    std::vector<Section> out;
    std::istringstream in(map_text);
    std::string line;
    std::string pending;
    auto add = [&out](const std::string& name, const std::string& addr_text, const std::string& size_text) {
        std::uint64_t addr = 0, size = 0;
        if (!hex_token(addr_text, addr) || !hex_token(size_text, size) || size == 0) return;
        if (!regular_section_name(name)) return;
        Section s;
        s.name = name;
        s.addr = addr;
        s.size = size;
        s.kind = kind_of_output(name);
        out.push_back(s);
    };
    while (std::getline(in, line)) {
        std::istringstream words(line);
        std::vector<std::string> tokens;
        std::string tok;
        while (words >> tok) tokens.push_back(tok);
        if (!line.empty() && line[0] == '.') {
            if (tokens.size() >= 3) {
                add(tokens[0], tokens[1], tokens[2]);
                pending.clear();
            } else if (tokens.size() == 1) {
                pending = tokens[0];
            } else {
                pending.clear();
            }
        } else if (!pending.empty() && !line.empty() && line[0] == ' ' && tokens.size() >= 2) {
            add(pending, tokens[0], tokens[1]);
            pending.clear();
        } else {
            pending.clear();
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const Section& a, const Section& b) { return a.size > b.size; });
    return out;
}

Report build_report(const Input& in) {
    Report report;
    Image img;
    std::string elf_error;
    const bool have_elf = is_file(in.elf) && read_image(in.elf, img, elf_error);
    report.linked = have_elf;
    std::error_code ec;
    if (is_file(in.bin)) report.bin_size = fs::file_size(fs::u8path(in.bin), ec);
    const std::string map_text = read_text(in.map);

    report.regions = in.regions;
    const std::vector<Usage> usage = parse_usage(in.log);
    for (const Usage& u : usage) {
        bool known = false;
        for (const Region& r : report.regions) known = known || r.name == u.name;
        if (!known) {
            Region r;
            r.name = u.name;
            r.length = u.size;
            report.regions.push_back(r);
        }
    }
    const std::vector<std::uint64_t> elf_used = have_elf
        ? elf_region_usage(img, report.regions)
        : std::vector<std::uint64_t>(report.regions.size(), 0);
    for (std::size_t i = 0; i < report.regions.size(); ++i) {
        Region& r = report.regions[i];
        bool from_table = false;
        for (const Usage& u : usage) {
            if (u.name == r.name) {
                r.used = u.used;
                from_table = true;
                break;
            }
        }
        if (!from_table) r.used = elf_used[i];
        // The image written to flash also holds the code, which the ELF data segments of the flash bus do not count.
        if (!from_table && r.name.find("FLASH") != std::string::npos && report.bin_size > r.used) {
            r.used = report.bin_size;
        }
        r.overflow = r.used > r.length ? r.used - r.length : 0;
        if (r.overflow > 0 && report.error.empty()) {
            report.error = r.name + " переполнен на " + std::to_string(r.overflow) + " байт: занято "
                + std::to_string(r.used) + " из " + std::to_string(r.length) + " байт";
        }
    }

    if (have_elf) {
        report.sections = elf_sections(img);
        report.symbols = elf_symbols(img);
    } else {
        report.sections = parse_map_sections(map_text);
    }
    std::stable_sort(report.sections.begin(), report.sections.end(), [](const Section& a, const Section& b) {
        return a.size > b.size;
    });
    std::sort(report.symbols.begin(), report.symbols.end(), [](const Symbol& a, const Symbol& b) {
        return a.size != b.size ? a.size > b.size : a.name < b.name;
    });
    report.objects = parse_map_objects(map_text);
    return report;
}

Disassembly parse_disasm(const std::vector<std::string>& output) {
    Disassembly out;
    for (const std::string& raw : output) {
        if (raw.empty()) continue;
        const auto colon = raw.find(':');
        if (colon == std::string::npos) continue;
        std::string addr_text = raw.substr(0, colon);
        while (!addr_text.empty() && addr_text[0] == ' ') addr_text.erase(0, 1);
        if (!is_hex(addr_text)) {
            // "08000170 <main>:"
            const auto lt = raw.find('<');
            const auto gt = raw.rfind(">:");
            if (lt != std::string::npos && gt != std::string::npos && gt > lt) {
                std::string label_addr = raw.substr(0, lt);
                while (!label_addr.empty() && label_addr.back() == ' ') label_addr.pop_back();
                if (is_hex(label_addr)) {
                    DisasmLine line;
                    line.addr = std::strtoull(label_addr.c_str(), nullptr, 16);
                    line.label = true;
                    line.text = raw.substr(lt + 1, gt - lt - 1);
                    out.functions.push_back({line.text, out.lines.size()});
                    out.lines.push_back(line);
                }
            }
            continue;
        }
        DisasmLine line;
        line.addr = std::strtoull(addr_text.c_str(), nullptr, 16);
        const auto tab1 = raw.find('\t', colon);
        if (tab1 == std::string::npos) continue;
        const auto tab2 = raw.find('\t', tab1 + 1);
        line.bytes = raw.substr(tab1 + 1, tab2 == std::string::npos ? std::string::npos : tab2 - tab1 - 1);
        while (!line.bytes.empty() && line.bytes.back() == ' ') line.bytes.pop_back();
        if (tab2 != std::string::npos) {
            line.text = raw.substr(tab2 + 1);
            std::replace(line.text.begin(), line.text.end(), '\t', ' ');
        }
        out.lines.push_back(line);
    }
    return out;
}

} // namespace analysis
