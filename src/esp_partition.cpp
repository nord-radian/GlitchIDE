#include "esp_partition.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <initializer_list>
#include <set>
#include <stdexcept>

namespace esp::partition {

namespace {

constexpr std::uint32_t kMaxPartitionLength = 0xC00;
constexpr std::uint32_t kPartitionTableSize = 0x1000;
constexpr std::uint32_t kNvsRwMinPartitionSize = 0x3000;
constexpr std::uint8_t kMagic[2] = {0xAA, 0x50};
constexpr std::uint8_t kMd5Begin[2] = {0xEB, 0xEB};

constexpr int kApp = 0x00;
constexpr int kData = 0x01;
constexpr int kBootloader = 0x02;
constexpr int kPartitionTable = 0x03;

constexpr int kOtaSlots = 16;
constexpr int kTeeSlots = 2;
constexpr int kMinOtaSubtype = 0x10;
constexpr int kMinTeeSubtype = 0x30;

struct InputError {
    std::string message;
};

using Keywords = std::vector<std::pair<std::string, int>>;

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string strip(const std::string& s) {
    std::size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::vector<std::string> split_keep_empty(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == sep) {
            out.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    out.push_back(cur);
    return out;
}

std::string hex(std::uint64_t v) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "0x%llx", static_cast<unsigned long long>(v));
    return buf;
}

// Python's int(text, 0): an optional sign, then a 0x/0o/0b prefix or decimal digits.
bool python_int(const std::string& text, long long& out) {
    std::size_t i = 0;
    bool neg = false;
    if (i < text.size() && (text[i] == '+' || text[i] == '-')) {
        neg = text[i] == '-';
        ++i;
    }
    int base = 10;
    if (i + 1 < text.size() && text[i] == '0') {
        const char p = static_cast<char>(std::tolower(static_cast<unsigned char>(text[i + 1])));
        if (p == 'x') base = 16;
        else if (p == 'o') base = 8;
        else if (p == 'b') base = 2;
        if (base != 10) i += 2;
    }
    if (base == 10 && i + 1 < text.size() && text[i] == '0') {
        // A decimal literal may not have leading zeros (only zero itself).
        for (std::size_t k = i; k < text.size(); ++k) {
            if (text[k] != '0') return false;
        }
    }
    if (i >= text.size()) return false;
    long long value = 0;
    bool any = false;
    for (; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '_' && any && i + 1 < text.size()) continue;
        int digit;
        if (std::isdigit(static_cast<unsigned char>(c))) digit = c - '0';
        else if (std::isalpha(static_cast<unsigned char>(c))) digit = std::tolower(static_cast<unsigned char>(c)) - 'a' + 10;
        else return false;
        if (digit >= base) return false;
        value = value * base + digit;
        any = true;
    }
    if (!any) return false;
    out = neg ? -value : value;
    return true;
}

// parse_int of the Python tool: k/m suffixes, integers and keywords.
long long parse_int(const std::string& v, const Keywords* keywords) {
    const std::string lo = lower(v);
    for (const auto& [letter, multiplier] : {std::pair<char, long long>{'k', 1024}, std::pair<char, long long>{'m', 1024 * 1024}}) {
        if (!lo.empty() && lo.back() == letter) return parse_int(v.substr(0, v.size() - 1), keywords) * multiplier;
    }
    long long n = 0;
    if (python_int(v, n)) return n;
    if (!keywords || keywords->empty()) throw InputError{"Invalid field value " + v};
    for (const auto& [name, value] : *keywords) {
        if (name == lo) return value;
    }
    std::string known;
    for (const auto& kw : *keywords) known += (known.empty() ? "" : ", ") + kw.first;
    throw InputError{"Value '" + v + "' is not valid. Known keywords: " + known};
}

// MD5 (RFC 1321), used for the partition table checksum record.
std::array<std::uint8_t, 16> md5(const std::vector<std::uint8_t>& data) {
    static const std::uint32_t K[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
    static const int R[64] = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
                              5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20,
                              4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
                              6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};
    std::uint32_t h[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
    std::vector<std::uint8_t> msg = data;
    const std::uint64_t bits = static_cast<std::uint64_t>(data.size()) * 8;
    msg.push_back(0x80);
    while (msg.size() % 64 != 56) msg.push_back(0);
    for (int i = 0; i < 8; ++i) msg.push_back(static_cast<std::uint8_t>(bits >> (8 * i)));
    for (std::size_t off = 0; off < msg.size(); off += 64) {
        std::uint32_t w[16];
        for (int i = 0; i < 16; ++i) {
            const std::size_t p = off + static_cast<std::size_t>(i) * 4;
            w[i] = msg[p] | (msg[p + 1] << 8) | (msg[p + 2] << 16) | (std::uint32_t(msg[p + 3]) << 24);
        }
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        for (int i = 0; i < 64; ++i) {
            std::uint32_t f;
            int g;
            if (i < 16) {
                f = (b & c) | (~b & d);
                g = i;
            } else if (i < 32) {
                f = (d & b) | (~d & c);
                g = (5 * i + 1) % 16;
            } else if (i < 48) {
                f = b ^ c ^ d;
                g = (3 * i + 5) % 16;
            } else {
                f = c ^ (b | ~d);
                g = (7 * i) % 16;
            }
            const std::uint32_t t = d;
            d = c;
            c = b;
            const std::uint32_t x = a + f + K[i] + w[g];
            b = b + ((x << R[i]) | (x >> (32 - R[i])));
            a = t;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
    }
    std::array<std::uint8_t, 16> out{};
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) out[static_cast<std::size_t>(i) * 4 + j] = static_cast<std::uint8_t>(h[i] >> (8 * j));
    }
    return out;
}

std::string hex_bytes(const std::uint8_t* p, std::size_t n) {
    std::string out;
    char buf[3];
    for (std::size_t i = 0; i < n; ++i) {
        std::snprintf(buf, sizeof buf, "%02x", p[i]);
        out += buf;
    }
    return out;
}

struct Entry {
    std::string name;
    int type = -1;
    int subtype = -1;
    std::optional<long long> offset;
    std::optional<long long> size;
    bool encrypted = false;
    bool readonly = false;
    int line_no = 0;
};

bool same_fields(const Entry& a, const Entry& b) {
    return a.name == b.name && a.type == b.type && a.subtype == b.subtype && a.offset == b.offset && a.size == b.size;
}

class Generator {
public:
    Generator(const Options& options, const Log& log) : opt_(options), log_(log) {
        types_ = {{"bootloader", kBootloader}, {"partition_table", kPartitionTable}, {"app", kApp}, {"data", kData}};
        subtypes_[kBootloader] = {{"primary", 0x00}, {"ota", 0x01}, {"recovery", 0x02}};
        subtypes_[kPartitionTable] = {{"primary", 0x00}, {"ota", 0x01}};
        subtypes_[kApp] = {{"factory", 0x00}, {"test", 0x20}};
        subtypes_[kData] = {{"ota", 0x00},       {"phy", 0x01},        {"nvs", 0x02},       {"coredump", 0x03},
                            {"nvs_keys", 0x04},  {"efuse", 0x05},      {"undefined", 0x06}, {"esphttpd", 0x80},
                            {"fat", 0x81},       {"spiffs", 0x82},     {"littlefs", 0x83},  {"tee_ota", 0x90}};
        for (int i = 0; i < kOtaSlots; ++i) subtypes_[kApp].push_back({"ota_" + std::to_string(i), kMinOtaSubtype + i});
        for (int i = 0; i < kTeeSlots; ++i) subtypes_[kApp].push_back({"tee_" + std::to_string(i), kMinTeeSubtype + i});
        md5sum_ = options.md5;
        secure_ = options.secure;
        offset_part_table_ = options.offset;
        if (options.primary_bootloader_offset >= 0) primary_bootloader_offset_ = options.primary_bootloader_offset;
        if (options.recovery_bootloader_offset >= 0) recovery_bootloader_offset_ = options.recovery_bootloader_offset;
    }

    void status(const std::string& msg) const {
        if (!opt_.quiet) log_(msg, false);
    }
    void critical(const std::string& msg) const { log_(msg, true); }

    int type_as_int(const std::string& name) const {
        for (const auto& [n, v] : types_) {
            if (n == name) return v;
        }
        return static_cast<int>(python_int_or_throw(name));
    }

    int subtype_as_int(int type, const std::string& name) const {
        const auto it = subtypes_.find(type);
        if (it != subtypes_.end()) {
            for (const auto& [n, v] : it->second) {
                if (n == name) return v;
            }
        }
        return static_cast<int>(python_int_or_throw(name));
    }

    int subtype_by_name(int type, const std::string& name) const { return subtype_value(type, name); }

    static long long python_int_or_throw(const std::string& text) {
        long long n = 0;
        if (!python_int(text, n)) throw InputError{"invalid literal for int() with base 0: '" + text + "'"};
        return n;
    }

    void validate_primary() const {
        if (primary_bootloader_offset_ && *primary_bootloader_offset_ >= static_cast<long long>(offset_part_table_)) {
            throw InputError{"Unsupported configuration. Primary bootloader must be below partition table. Check --primary-bootloader-offset=" +
                             hex(*primary_bootloader_offset_) + " and --offset=" + hex(offset_part_table_)};
        }
    }

    // Python's add_extra_subtypes: entries are "type,subtype,0xNN".
    void add_extra_subtypes() {
        for (const std::string& line : opt_.extra_subtypes) {
            const std::vector<std::string> fields = [&] {
                std::vector<std::string> f;
                for (const std::string& part : split_keep_empty(line, ',')) f.push_back(strip(part));
                return f;
            }();
            try {
                const int type = get_partition_type(fields.at(0));
                const long long value = hex_value(fields.at(2));
                for (const auto& [key, values] : subtypes_) {
                    if (key != type) continue;
                    for (const auto& kv : values) {
                        if (kv.second == value) throw InputError{"Found duplicate value in partition subtype"};
                    }
                }
                auto& list = subtypes_[type];
                auto it = std::find_if(list.begin(), list.end(), [&](const auto& kv) { return kv.first == fields.at(1); });
                if (it != list.end()) {
                    it->second = static_cast<int>(value);
                } else {
                    list.push_back({fields.at(1), static_cast<int>(value)});
                }
            } catch (const InputError& e) {
                if (e.message.rfind("Found duplicate", 0) == 0) throw;
                throw InputError{"Error parsing custom subtypes: " + e.message};
            } catch (const std::out_of_range&) {
                throw InputError{"Error parsing custom subtypes: " + line};
            }
        }
    }

    // Partition table from the input bytes: CSV or binary.
    bool from_file(const std::vector<std::uint8_t>& data, std::vector<Entry>& table, bool& is_binary) {
        if (data.size() >= 2 && data[0] == kMagic[0] && data[1] == kMagic[1]) {
            status("Parsing binary partition input...");
            table = from_binary(data);
            is_binary = true;
            return true;
        }
        status("Parsing CSV input...");
        table = from_csv(decode_text(data));
        is_binary = false;
        return true;
    }

    std::vector<Entry> from_csv(const std::string& text) {
        std::vector<Entry> res;
        std::vector<std::string> lines = split_lines(text);
        for (std::size_t i = 0; i < lines.size(); ++i) {
            const std::string line = strip(expand_vars(lines[i]));
            if (line.empty() || line[0] == '#') continue;
            try {
                res.push_back(entry_from_csv(line, static_cast<int>(i) + 1));
            } catch (const InputError& e) {
                throw InputError{"Error at line " + std::to_string(i + 1) + ": " + e.message +
                                 "\nPlease check extra_partition_subtypes.inc file in build/config directory"};
            }
        }

        // Fill in missing offsets and negative sizes.
        long long last_end = static_cast<long long>(offset_part_table_) + kPartitionTableSize;
        for (std::size_t idx = 0; idx < res.size(); ++idx) {
            Entry& e = res[idx];
            const bool is_primary_bootloader = e.type == kBootloader && e.subtype == subtype_value(kBootloader, "primary");
            const bool is_primary_pt = e.type == kPartitionTable && e.subtype == subtype_value(kPartitionTable, "primary");
            if (is_primary_bootloader || is_primary_pt) continue;
            if (e.offset && *e.offset < last_end) {
                if (same_fields(e, res[0])) {
                    throw InputError{"CSV Error at line " + std::to_string(e.line_no) + ": Partitions overlap. Partition sets offset " +
                                     hex(*e.offset) + ". But partition table occupies the whole sector " + hex(offset_part_table_) +
                                     ". Use a free offset " + hex(last_end) + " or higher."};
                }
                throw InputError{"CSV Error at line " + std::to_string(e.line_no) + ": Partitions overlap. Partition sets offset " +
                                 hex(*e.offset) + ". Previous partition ends " + hex(last_end)};
            }
            if (!e.offset) {
                const long long pad_to = alignment_offset(e.type);
                if (last_end % pad_to != 0) last_end += pad_to - (last_end % pad_to);
                e.offset = last_end;
            }
            if (*e.size < 0) e.size = -*e.size - *e.offset;
            last_end = *e.offset + *e.size;
        }
        return res;
    }

    void verify(const std::vector<Entry>& table) const {
        for (const Entry& p : table) verify_entry(p);

        std::map<std::string, int> counts;
        for (const Entry& p : table) counts[p.name]++;
        std::set<std::string> duplicates;
        for (const auto& [name, n] : counts) {
            if (n > 1) duplicates.insert(name);
        }
        if (!duplicates.empty()) {
            critical("A list of partitions that have the same name:");
            std::vector<Entry> sorted = table;
            std::stable_sort(sorted.begin(), sorted.end(), [](const Entry& a, const Entry& b) { return a.name < b.name; });
            for (const Entry& p : sorted) {
                if (duplicates.count(p.name)) critical(to_csv_row(p, false));
            }
            throw InputError{"Partition names must be unique"};
        }

        std::vector<Entry> by_offset = table;
        std::stable_sort(by_offset.begin(), by_offset.end(),
                         [](const Entry& a, const Entry& b) { return *a.offset < *b.offset; });
        const Entry* last = nullptr;
        for (const Entry& p : by_offset) {
            if (*p.offset < static_cast<long long>(offset_part_table_) + kPartitionTableSize) {
                const bool is_primary_bootloader = p.type == kBootloader && p.subtype == subtype_value(kBootloader, "primary");
                const bool is_primary_pt = p.type == kPartitionTable && p.subtype == subtype_value(kPartitionTable, "primary");
                if (!(is_primary_bootloader || is_primary_pt)) {
                    throw InputError{"Partition offset " + hex(*p.offset) + " is below " +
                                     hex(offset_part_table_ + kPartitionTableSize)};
                }
            }
            if (last && *p.offset < *last->offset + *last->size) {
                throw InputError{"Partition at " + hex(*p.offset) + " overlaps " + hex(*last->offset) + "-" +
                                 hex(*last->offset + *last->size - 1)};
            }
            last = &p;
        }

        check_otadata(table, kData, subtype_value(kData, "ota"), "otadata", "\"ota\"(0)");
        check_otadata(table, kData, subtype_value(kData, "tee_ota"), "TEE otadata", "\"tee_ota\"(0x90)");
    }

    void verify_size_fits(const std::vector<Entry>& table, long long flash_size_bytes) const {
        const long long table_size = flash_size(table);
        if (flash_size_bytes < table_size) {
            const double mb = 1024.0 * 1024.0;
            char buf[512];
            std::snprintf(buf, sizeof buf,
                          "Partitions tables occupies %.1fMB of flash (%lld bytes) which does not fit in configured flash size %lldMB. "
                          "Change the flash size in menuconfig under the 'Serial Flasher Config' menu.",
                          static_cast<double>(table_size) / mb, table_size, static_cast<long long>(flash_size_bytes / mb));
            throw InputError{buf};
        }
    }

    std::vector<std::uint8_t> to_binary(const std::vector<Entry>& table) const {
        std::vector<std::uint8_t> result;
        for (const Entry& e : table) {
            const std::vector<std::uint8_t> row = entry_to_binary(e);
            result.insert(result.end(), row.begin(), row.end());
        }
        if (md5sum_) {
            const auto digest = md5(result);
            result.insert(result.end(), kMd5Begin, kMd5Begin + 2);
            result.insert(result.end(), 14, 0xFF);
            result.insert(result.end(), digest.begin(), digest.end());
        }
        if (result.size() >= kMaxPartitionLength) {
            throw InputError{"Binary partition table length (" + std::to_string(result.size()) + ") longer than max"};
        }
        result.resize(kMaxPartitionLength, 0xFF);
        return result;
    }

    std::string to_csv(const std::vector<Entry>& table) const {
        std::string out = "# ESP-IDF Partition Table\n# Name, Type, SubType, Offset, Size, Flags\n";
        for (const Entry& e : table) out += to_csv_row(e, false) + "\n";
        return out;
    }

    std::vector<Entry> from_binary(const std::vector<std::uint8_t>& b) const {
        std::vector<Entry> result;
        std::vector<std::uint8_t> md5_input;
        for (std::size_t o = 0; o < b.size(); o += 32) {
            const std::size_t len = std::min<std::size_t>(32, b.size() - o);
            if (len != 32) throw InputError{"Partition table length must be a multiple of 32 bytes"};
            const std::vector<std::uint8_t> data(b.begin() + static_cast<std::ptrdiff_t>(o), b.begin() + static_cast<std::ptrdiff_t>(o + 32));
            if (std::all_of(data.begin(), data.end(), [](std::uint8_t c) { return c == 0xFF; })) return result;
            if (md5sum_ && data[0] == kMd5Begin[0] && data[1] == kMd5Begin[1]) {
                const auto digest = md5(md5_input);
                if (std::equal(digest.begin(), digest.end(), data.begin() + 16)) {
                    continue;
                }
                throw InputError{"MD5 checksums don't match! (computed: 0x" + hex_bytes(digest.data(), 16) + ", parsed: 0x" +
                                 hex_bytes(data.data() + 16, 16) + ")"};
            }
            md5_input.insert(md5_input.end(), data.begin(), data.end());
            result.push_back(entry_from_binary(data));
        }
        throw InputError{"Partition table is missing an end-of-table marker"};
    }

private:
    const Options& opt_;
    const Log& log_;
    std::vector<std::pair<std::string, int>> types_;
    std::map<int, Keywords> subtypes_;
    bool md5sum_ = true;
    std::string secure_;
    std::uint32_t offset_part_table_ = 0x8000;
    std::optional<long long> primary_bootloader_offset_;
    std::optional<long long> recovery_bootloader_offset_;

    static std::vector<std::string> split_lines(const std::string& text) {
        std::vector<std::string> lines;
        std::string cur;
        for (std::size_t i = 0; i < text.size(); ++i) {
            if (text[i] == '\r') {
                lines.push_back(cur);
                cur.clear();
                if (i + 1 < text.size() && text[i + 1] == '\n') ++i;
            } else if (text[i] == '\n') {
                lines.push_back(cur);
                cur.clear();
            } else {
                cur += text[i];
            }
        }
        if (!cur.empty()) lines.push_back(cur);
        return lines;
    }

    // Python's get_encoding: UTF-8 (BOM removed) or UTF-16 with a BOM.
    static std::string decode_text(const std::vector<std::uint8_t>& data) {
        if (data.size() >= 2 && ((data[0] == 0xFF && data[1] == 0xFE) || (data[0] == 0xFE && data[1] == 0xFF))) {
            const bool le = data[0] == 0xFF;
            std::string out;
            for (std::size_t i = 2; i + 1 < data.size(); i += 2) {
                const std::uint32_t unit = le ? (data[i] | (data[i + 1] << 8)) : ((data[i] << 8) | data[i + 1]);
                if (unit < 0x80) out += static_cast<char>(unit);
                else if (unit < 0x800) {
                    out += static_cast<char>(0xC0 | (unit >> 6));
                    out += static_cast<char>(0x80 | (unit & 0x3F));
                } else {
                    out += static_cast<char>(0xE0 | (unit >> 12));
                    out += static_cast<char>(0x80 | ((unit >> 6) & 0x3F));
                    out += static_cast<char>(0x80 | (unit & 0x3F));
                }
            }
            return out;
        }
        std::size_t start = 0;
        if (data.size() >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF) start = 3;
        return std::string(data.begin() + static_cast<std::ptrdiff_t>(start), data.end());
    }

    // os.path.expandvars: $NAME and ${NAME} from the environment, unknown names are left as written.
    static std::string expand_vars(const std::string& s) {
        std::string out;
        for (std::size_t i = 0; i < s.size(); ++i) {
            if (s[i] != '$' || i + 1 >= s.size()) {
                out += s[i];
                continue;
            }
            std::string name;
            std::size_t end = i + 1;
            if (s[i + 1] == '{') {
                const std::size_t close = s.find('}', i + 2);
                if (close == std::string::npos) {
                    out += s[i];
                    continue;
                }
                name = s.substr(i + 2, close - i - 2);
                end = close + 1;
            } else {
                while (end < s.size() && (std::isalnum(static_cast<unsigned char>(s[end])) || s[end] == '_')) ++end;
                name = s.substr(i + 1, end - i - 1);
                if (name.empty()) {
                    out += s[i];
                    continue;
                }
            }
            const char* value = std::getenv(name.c_str());
            if (value) out += value;
            else out += s.substr(i, end - i);
            i = end - 1;
        }
        // A line that starts with an unescaped $NAME refers to a variable that is not set.
        if (out.size() >= 2 && out[0] == '$' && (std::isalpha(static_cast<unsigned char>(out[1])) || out[1] == '_')) {
            std::size_t e = 1;
            while (e < out.size() && (std::isalnum(static_cast<unsigned char>(out[e])) || out[e] == '_')) ++e;
            throw InputError{"unknown variable '" + out.substr(1, e - 1) + "'"};
        }
        return out;
    }

    static long long hex_value(const std::string& text) {
        char* end = nullptr;
        const long long v = std::strtoll(text.c_str(), &end, 16);
        if (text.empty() || *end != '\0') throw InputError{"invalid hex value " + text};
        return v;
    }

    int get_partition_type(const std::string& ptype) const {
        if (ptype == "app") return kApp;
        if (ptype == "data") return kData;
        if (ptype == "bootloader") return kBootloader;
        if (ptype == "partition_table") return kPartitionTable;
        throw InputError{"Invalid partition type"};
    }

    int subtype_value(int type, const std::string& name) const {
        const auto it = subtypes_.find(type);
        if (it == subtypes_.end()) return -1;
        for (const auto& [n, v] : it->second) {
            if (n == name) return v;
        }
        return -1;
    }

    long long alignment_offset(int type) const {
        switch (type) {
            case kApp: return 0x10000;
            case kData: return 0x1000;
            case kBootloader: return 0x1000;
            case kPartitionTable: return 0x1000;
            default: return 0x1000;
        }
    }

    long long alignment_size(int type) const {
        if (type == kApp) {
            if (secure_ == "v1") return 0x10000;
            return 0x1000;
        }
        return 1;
    }

    int parse_type_field(const std::string& text) const {
        if (text.empty()) throw InputError{"Field 'type' can't be left empty."};
        const Keywords kw = types_;
        return static_cast<int>(parse_int(text, &kw));
    }

    int parse_subtype_field(const std::string& text, int type) const {
        if (text.empty()) {
            if (type == kApp) throw InputError{"App partition cannot have an empty subtype"};
            return subtype_value(kData, "undefined");
        }
        const auto it = subtypes_.find(type);
        const Keywords empty;
        return static_cast<int>(parse_int(text, it == subtypes_.end() ? &empty : &it->second));
    }

    std::optional<long long> parse_address_field(const std::string& text, int type, int subtype) const {
        if (type == kBootloader) {
            if (subtype == subtype_value(kBootloader, "primary")) {
                if (!primary_bootloader_offset_) throw InputError{"Primary bootloader offset is not defined. Please use --primary-bootloader-offset"};
                return primary_bootloader_offset_;
            }
            if (subtype == subtype_value(kBootloader, "recovery")) {
                if (!recovery_bootloader_offset_) {
                    throw InputError{"Recovery bootloader offset is not defined. Please use --recovery-bootloader-offset"};
                }
                return recovery_bootloader_offset_;
            }
        }
        if (type == kPartitionTable && subtype == subtype_value(kPartitionTable, "primary")) return offset_part_table_;
        if (text.empty()) return std::nullopt;
        return parse_int(text, nullptr);
    }

    std::optional<long long> parse_size_field(const std::string& text, int type) const {
        if (type == kBootloader) {
            if (!primary_bootloader_offset_) throw InputError{"Primary bootloader offset is not defined. Please use --primary-bootloader-offset"};
            return static_cast<long long>(offset_part_table_) - *primary_bootloader_offset_;
        }
        if (type == kPartitionTable) return kPartitionTableSize;
        if (text.empty()) return std::nullopt;
        return parse_int(text, nullptr);
    }

    Entry entry_from_csv(const std::string& line, int line_no) const {
        const std::vector<std::string> raw = split_keep_empty(line + ",,,,", ',');
        std::vector<std::string> fields;
        for (const std::string& f : raw) fields.push_back(strip(f));
        Entry e;
        e.line_no = line_no;
        e.name = fields[0];
        e.type = parse_type_field(fields[1]);
        e.subtype = parse_subtype_field(fields[2], e.type);
        e.offset = parse_address_field(fields[3], e.type, e.subtype);
        e.size = parse_size_field(fields[4], e.type);
        if (!e.size) throw InputError{"Size field can't be empty"};
        for (const std::string& flag : split_keep_empty(fields[5], ':')) {
            if (flag == "encrypted") e.encrypted = true;
            else if (flag == "readonly") e.readonly = true;
            else if (!flag.empty()) throw InputError{"CSV flag column contains unknown flag '" + flag + "'"};
        }
        return e;
    }

    void verify_entry(const Entry& p) const {
        auto invalid = [&](const std::string& message) { return InputError{"Partition " + p.name + " invalid: " + message}; };
        const long long offset_align = alignment_offset(p.type);
        if (*p.offset % offset_align) throw invalid("Offset " + hex(*p.offset) + " is not aligned to " + hex(offset_align));
        if (p.type == kApp) {
            const long long size_align = alignment_size(p.type);
            if (*p.size % size_align) throw invalid("Size " + hex(*p.size) + " is not aligned to " + hex(size_align));
        }
        const auto tit = std::find_if(types_.begin(), types_.end(), [&](const auto& kv) { return kv.first == p.name; });
        if (tit != types_.end() && tit->second != p.type) {
            critical("WARNING: Partition has name '" + p.name + "' which is a partition type, but does not match this partition's type (" +
                     hex(p.type) + "). Mistake in partition table?");
        }
        bool is_subtype_name = false;
        for (const auto& [type, values] : subtypes_) {
            for (const auto& kv : values) {
                if (kv.first == p.name) is_subtype_name = true;
            }
        }
        if (is_subtype_name && subtype_value(p.type, p.name) != p.subtype) {
            critical("WARNING: Partition has name '" + p.name + "' which is a partition subtype, but this partition has non-matching type " +
                     hex(p.type) + " and subtype " + hex(p.subtype) + ". Mistake in partition table?");
        }
        const int ota = subtype_value(kData, "ota");
        const int coredump = subtype_value(kData, "coredump");
        if (p.type == kData && (p.subtype == ota || p.subtype == coredump) && p.readonly) {
            throw invalid("'" + p.name + "' partition of type " + std::to_string(p.type) + " and subtype " + std::to_string(p.subtype) +
                          " is always read-write and cannot be read-only");
        }
        if (p.type == kData && p.subtype == subtype_value(kData, "nvs")) {
            if (*p.size < static_cast<long long>(kNvsRwMinPartitionSize) && !p.readonly) {
                throw invalid("'" + p.name + "' partition of type " + std::to_string(p.type) + " and subtype " +
                              std::to_string(p.subtype) + " of this size (" + hex(*p.size) +
                              ") must be flagged as 'readonly' (the size of read/write NVS has to be at least " +
                              hex(kNvsRwMinPartitionSize) + ")");
            }
        }
    }

    void check_otadata(const std::vector<Entry>& table, int type, int subtype, const std::string& label,
                       const std::string& subtype_text) const {
        std::vector<const Entry*> found;
        for (const Entry& p : table) {
            if (p.type == type && p.subtype == subtype) found.push_back(&p);
        }
        if (found.size() > 1) {
            for (const Entry* p : found) critical(to_csv_row(*p, false));
            if (label == "otadata") {
                throw InputError{"Found multiple otadata partitions. Only one partition can be defined with type=\"data\"(1) and subtype=" +
                                 subtype_text + "."};
            }
            throw InputError{"Found multiple TEE otadata partitions. Only one partition can be defined with type=\"data\"(1) and subtype=" +
                             subtype_text + "."};
        }
        if (found.size() == 1 && *found[0]->size != 0x2000) {
            critical(to_csv_row(*found[0], false));
            throw InputError{label + " partition must have size = 0x2000"};
        }
    }

    long long flash_size(const std::vector<Entry>& table) const {
        if (table.empty()) return 0;
        const Entry* last = &table[0];
        for (const Entry& p : table) {
            if (*p.offset > *last->offset) last = &p;
        }
        return *last->offset + *last->size;
    }

    std::vector<std::uint8_t> entry_to_binary(const Entry& e) const {
        std::uint32_t flags = 0;
        if (e.encrypted) flags |= 1u << 0;
        if (e.readonly) flags |= 1u << 1;
        std::vector<std::uint8_t> out;
        out.push_back(kMagic[0]);
        out.push_back(kMagic[1]);
        out.push_back(static_cast<std::uint8_t>(e.type));
        out.push_back(static_cast<std::uint8_t>(e.subtype));
        auto put32 = [&](std::uint32_t v) {
            for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
        };
        put32(static_cast<std::uint32_t>(*e.offset));
        put32(static_cast<std::uint32_t>(*e.size));
        for (int i = 0; i < 16; ++i) out.push_back(i < static_cast<int>(e.name.size()) ? static_cast<std::uint8_t>(e.name[static_cast<std::size_t>(i)]) : 0);
        put32(flags);
        return out;
    }

    Entry entry_from_binary(const std::vector<std::uint8_t>& b) const {
        Entry e;
        e.type = b[2];
        e.subtype = b[3];
        e.offset = static_cast<long long>(b[4] | (b[5] << 8) | (b[6] << 16) | (std::uint32_t(b[7]) << 24));
        e.size = static_cast<long long>(b[8] | (b[9] << 8) | (b[10] << 16) | (std::uint32_t(b[11]) << 24));
        std::string name(b.begin() + 12, b.begin() + 28);
        const std::size_t nul = name.find('\0');
        if (nul != std::string::npos) name = name.substr(0, nul);
        e.name = name;
        if (b[0] != kMagic[0] || b[1] != kMagic[1]) {
            char buf[32];
            std::snprintf(buf, sizeof buf, "\\x%02x\\x%02x", b[0], b[1]);
            throw InputError{std::string("Invalid magic bytes (b'") + buf + "') for partition definition"};
        }
        std::uint32_t flags = static_cast<std::uint32_t>(b[28] | (b[29] << 8) | (b[30] << 16) | (std::uint32_t(b[31]) << 24));
        if (flags & (1u << 0)) {
            e.encrypted = true;
            flags &= ~(1u << 0);
        }
        if (flags & (1u << 1)) {
            e.readonly = true;
            flags &= ~(1u << 1);
        }
        if (flags != 0) {
            char buf[16];
            std::snprintf(buf, sizeof buf, "0x%08x", flags);
            critical(std::string("WARNING: Partition definition had unknown flag(s) ") + buf + ". Newer binary format?");
        }
        return e;
    }

    // to_csv of one partition with the full (not simple) formatting.
    std::string to_csv_row(const Entry& e, bool simple) const {
        auto addr = [&](long long a, bool include_sizes) {
            if (!simple && include_sizes) {
                if (a % 0x100000 == 0) return std::to_string(a / 0x100000) + "M";
                if (a % 0x400 == 0) return std::to_string(a / 0x400) + "K";
            }
            return hex(static_cast<std::uint64_t>(a));
        };
        auto keyword = [&](int t, const Keywords& kws) {
            if (!simple) {
                for (const auto& [name, v] : kws) {
                    if (t == v) return name;
                }
            }
            return std::to_string(t);
        };
        std::string flags;
        if (e.encrypted) flags += "encrypted";
        if (e.readonly) flags += std::string(flags.empty() ? "" : ":") + "readonly";
        const Keywords types = types_;
        const auto sit = subtypes_.find(e.type);
        const Keywords empty;
        return e.name + "," + keyword(e.type, types) + "," +
               keyword(e.subtype, sit == subtypes_.end() ? empty : sit->second) + "," + addr(*e.offset, false) + "," +
               addr(*e.size, true) + "," + flags;
    }

};

} // namespace

bool convert(const std::vector<std::uint8_t>& input, const Options& options, const Log& log, std::vector<std::uint8_t>& output,
             bool& output_is_text, std::string& error) {
    try {
        Generator g(options, log);
        g.validate_primary();
        g.add_extra_subtypes();
        std::vector<Entry> table;
        bool is_binary = false;
        g.from_file(input, table, is_binary);
        if (options.verify) {
            g.status("Verifying table...");
            g.verify(table);
        }
        if (!options.flash_size.empty()) {
            std::string digits = options.flash_size;
            const std::size_t mb = digits.find("MB");
            if (mb != std::string::npos) digits = digits.substr(0, mb);
            g.verify_size_fits(table, static_cast<long long>(std::atoll(digits.c_str())) * 1024 * 1024);
        }
        if (is_binary) {
            const std::string text = g.to_csv(table);
            output.assign(text.begin(), text.end());
            output_is_text = true;
        } else {
            output = g.to_binary(table);
            output_is_text = false;
        }
        return true;
    } catch (const InputError& e) {
        error = e.message;
        return false;
    }
}

bool partition_info(const std::vector<std::uint8_t>& table, const Options& options, const Selector& selector,
                    const std::vector<std::string>& fields, std::string& line, std::string& error) {
    line.clear();
    try {
        const Log quiet = [](const std::string&, bool) {};
        Generator g(options, quiet);
        g.validate_primary();
        g.add_extra_subtypes();
        std::vector<Entry> entries;
        bool is_binary = false;
        g.from_file(table, entries, is_binary);
        std::vector<const Entry*> found;
        if (!selector.name.empty()) {
            for (const Entry& e : entries) {
                if (e.name == selector.name) {
                    found.push_back(&e);
                    break;
                }
            }
        } else if (!selector.type.empty() && !selector.subtype.empty()) {
            const int type = g.type_as_int(selector.type);
            const int subtype = g.subtype_as_int(type, selector.subtype);
            for (const Entry& e : entries) {
                if (e.type == type && e.subtype == subtype) found.push_back(&e);
            }
            if (!selector.part_list && found.size() > 1) found.resize(1);
        } else {
            static const std::vector<std::string> order = [] {
                std::vector<std::string> v = {"factory"};
                for (int i = 0; i < kOtaSlots; ++i) v.push_back("ota_" + std::to_string(i));
                return v;
            }();
            for (const std::string& sub : order) {
                const int subtype = g.subtype_by_name(kApp, sub);
                for (const Entry& e : entries) {
                    if (e.type == kApp && e.subtype == subtype) {
                        found.push_back(&e);
                        break;
                    }
                }
                if (!found.empty()) break;
            }
        }
        if (found.empty()) return true;
        if (!selector.part_list && found.size() > 1) found.resize(1);
        std::string out;
        for (const Entry* e : found) {
            for (const std::string& f : fields) {
                if (!out.empty()) out += " ";
                if (f == "name") out += e->name;
                else if (f == "type") out += std::to_string(e->type);
                else if (f == "subtype") out += std::to_string(e->subtype);
                else if (f == "offset") out += hex(static_cast<std::uint64_t>(*e->offset));
                else if (f == "size") out += hex(static_cast<std::uint64_t>(*e->size));
                else if (f == "encrypted") out += e->encrypted ? "True" : "False";
                else if (f == "readonly") out += e->readonly ? "True" : "False";
                else {
                    error = "Request for unknown partition info " + f;
                    return false;
                }
            }
        }
        line = out;
        return true;
    } catch (const InputError& e) {
        error = e.message;
        return false;
    }
}

} // namespace esp::partition
