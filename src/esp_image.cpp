#include "esp_image.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>

namespace esp {

namespace {

constexpr std::uint8_t kImageMagic = 0xE9;
constexpr std::uint8_t kChecksumMagic = 0xEF;
constexpr std::uint8_t kWpPinDisabled = 0xEE;
constexpr std::uint32_t kIromAlign = 0x10000;
constexpr std::uint32_t kSegHeaderLen = 8;
constexpr std::uint32_t kIromMapStart = 0x400D0000;
constexpr std::uint32_t kIromMapEnd = 0x40400000;
constexpr std::uint32_t kDromMapStart = 0x3F400000;
constexpr std::uint32_t kDromMapEnd = 0x3F800000;

bool is_flash_addr(std::uint32_t addr) {
    return (addr >= kIromMapStart && addr < kIromMapEnd) || (addr >= kDromMapStart && addr < kDromMapEnd);
}

bool is_flash_addr(std::uint32_t addr, const ImageOptions& options) {
    return (addr >= options.irom_start && addr < options.irom_end) ||
           (addr >= options.drom_start && addr < options.drom_end);
}

// SHA-256 (FIPS 180-4) for the image digest.
struct Sha256 {
    std::uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                          0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::uint8_t buf[64] = {};
    std::size_t used = 0;
    std::uint64_t bits = 0;

    static std::uint32_t rotr(std::uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

    void block(const std::uint8_t* p) {
        static const std::uint32_t k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        std::uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (std::uint32_t(p[i * 4]) << 24) | (std::uint32_t(p[i * 4 + 1]) << 16)
                 | (std::uint32_t(p[i * 4 + 2]) << 8) | std::uint32_t(p[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            const std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            const std::uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const std::uint32_t ch = (e & f) ^ (~e & g);
            const std::uint32_t t1 = hh + S1 + ch + k[i] + w[i];
            const std::uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t t2 = S0 + maj;
            hh = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

    void update(const std::uint8_t* data, std::size_t n) {
        bits += static_cast<std::uint64_t>(n) * 8;
        for (std::size_t i = 0; i < n; ++i) {
            buf[used++] = data[i];
            if (used == 64) {
                block(buf);
                used = 0;
            }
        }
    }

    void finish(std::uint8_t out[32]) {
        const std::uint64_t len = bits;
        const std::uint8_t one = 0x80, zero = 0;
        update(&one, 1);
        while (used != 56) update(&zero, 1);
        std::uint8_t lenb[8];
        for (int i = 0; i < 8; ++i) lenb[i] = static_cast<std::uint8_t>(len >> (56 - 8 * i));
        update(lenb, 8);
        for (int i = 0; i < 8; ++i) {
            for (int j = 0; j < 4; ++j) out[i * 4 + j] = static_cast<std::uint8_t>(h[i] >> (24 - 8 * j));
        }
    }
};

std::uint32_t rd16(const std::vector<std::uint8_t>& b, std::size_t at) {
    return b[at] | (b[at + 1] << 8);
}

std::uint32_t rd32(const std::vector<std::uint8_t>& b, std::size_t at) {
    return b[at] | (b[at + 1] << 8) | (b[at + 2] << 16) | (std::uint32_t(b[at + 3]) << 24);
}

// Writes the image into a growing buffer and keeps the ROM checksum of the segment data.
class Writer {
public:
    std::vector<std::uint8_t> out;
    std::uint8_t checksum = kChecksumMagic;
    std::uint32_t sha_at = 0;                // file offset of the ELF digest, 0 when there is none
    std::vector<std::uint8_t> sha;
    bool sha_misplaced = false;

    std::size_t tell() const { return out.size(); }

    void bytes(const std::uint8_t* p, std::size_t n) { out.insert(out.end(), p, p + n); }

    void u32(std::uint32_t v) {
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    }

    void segment(const Segment& s) {
        const std::size_t pos = out.size();
        std::vector<std::uint8_t> data = s.data;
        if (sha_at != 0 && sha_at >= pos && sha_at < pos + kSegHeaderLen + data.size()) {
            const std::size_t p = sha_at - pos - kSegHeaderLen;
            bool zero = sha_at - pos >= kSegHeaderLen && p + sha.size() <= data.size();
            for (std::size_t i = 0; zero && i < sha.size() && p + i < data.size(); ++i) zero = data[p + i] == 0;
            if (zero) {
                std::copy(sha.begin(), sha.end(), data.begin() + static_cast<std::ptrdiff_t>(p));
            } else {
                sha_misplaced = true;
            }
        }
        u32(s.addr);
        u32(static_cast<std::uint32_t>(data.size()));
        bytes(data.data(), data.size());
        for (std::uint8_t b : data) checksum ^= b;
    }

    // ESP32 flash-mapped segments: the ROM bootloader needs at least 0x24 bytes after a page boundary.
    void flash_segment(Segment s) {
        const std::uint32_t end = static_cast<std::uint32_t>(tell() + s.data.size() + kSegHeaderLen);
        const std::uint32_t rem = end % kIromAlign;
        if (rem < 0x24) s.data.resize(s.data.size() + (0x24 - rem), 0);
        segment(s);
    }
};

struct MapRange {
    std::uint32_t start, end;
    const char* name;
};

// ESP32 memory map as in esptool's targets/esp32.py; the names are not used, only which ranges an address falls in.
const MapRange kEsp32Map[] = {
    {0x00000000, 0x00010000, "PADDING"},   {0x3F400000, 0x3F800000, "DROM"},
    {0x3F800000, 0x3FC00000, "EXTRAM_DATA"}, {0x3FF80000, 0x3FF82000, "RTC_DRAM"},
    {0x3FF90000, 0x40000000, "BYTE_ACCESSIBLE"}, {0x3FFAE000, 0x40000000, "DRAM"},
    {0x3FFE0000, 0x3FFFFFFC, "DIRAM_DRAM"}, {0x40000000, 0x40070000, "IROM"},
    {0x40070000, 0x40078000, "CACHE_PRO"}, {0x40078000, 0x40080000, "CACHE_APP"},
    {0x40080000, 0x400A0000, "IRAM"},      {0x400A0000, 0x400BFFFC, "DIRAM_IRAM"},
    {0x400C0000, 0x400C2000, "RTC_IRAM"},  {0x400D0000, 0x40400000, "IROM"},
    {0x50000000, 0x50002000, "RTC_DATA"},
};

// Coarse memory type for merging adjacent segments: flash-mapped vs not, using the image's own ranges.
int memory_type(std::uint32_t addr, const ImageOptions& options) {
    if (addr >= options.irom_start && addr < options.irom_end) return 1;
    if (addr >= options.drom_start && addr < options.drom_end) return 2;
    return 0;
}

// Bytes of padding that put the next flash segment header at the same offset within a page as its address.
std::int64_t alignment_data_needed(const Segment& seg, std::size_t tell) {
    const std::int64_t align_past = static_cast<std::int64_t>(seg.addr % kIromAlign) - kSegHeaderLen;
    std::int64_t pad = (static_cast<std::int64_t>(kIromAlign) - static_cast<std::int64_t>(tell % kIromAlign)) + align_past;
    if (pad == 0 || pad == kIromAlign) return 0;
    pad -= kSegHeaderLen;
    if (pad < 0) pad += kIromAlign;
    return pad;
}

} // namespace

bool read_elf_segments(const std::string& path, std::vector<Segment>& segments, std::uint32_t& entry,
                       std::string& error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "не открыт ELF: " + path;
        return false;
    }
    const std::vector<std::uint8_t> file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (file.size() < 52 || std::memcmp(file.data(), "\x7f" "ELF", 4) != 0 || file[4] != 1 || file[5] != 1) {
        error = "не ELF32 little-endian: " + path;
        return false;
    }
    entry = rd32(file, 24);
    const std::size_t shoff = rd32(file, 32);
    const std::size_t shentsize = rd16(file, 46);
    const std::size_t shnum = rd16(file, 48);
    if (shentsize < 40 || shoff + shnum * shentsize > file.size()) {
        error = "повреждённая таблица секций в ELF";
        return false;
    }
    segments.clear();
    for (std::size_t i = 0; i < shnum; ++i) {
        const std::size_t sh = shoff + i * shentsize;
        const std::uint32_t type = rd32(file, sh + 4);
        const std::uint32_t flags = rd32(file, sh + 8);
        const std::uint32_t addr = rd32(file, sh + 12);
        const std::uint32_t off = rd32(file, sh + 16);
        const std::uint32_t size = rd32(file, sh + 20);
        if (!(flags & 0x2) || size == 0 || type == 8) continue; // SHF_ALLOC, not NOBITS
        if (off + size > file.size()) {
            error = "секция выходит за конец ELF";
            return false;
        }
        Segment s;
        s.addr = addr;
        s.data.assign(file.begin() + off, file.begin() + off + size);
        if (addr != 0) {
            while (s.data.size() % 4 != 0) s.data.push_back(0);
        }
        segments.push_back(std::move(s));
    }
    return true;
}

bool make_esp32_image(std::vector<Segment> segments, std::uint32_t entry, const ImageOptions& options,
                      std::vector<std::uint8_t>& out, std::string& error) {
    std::stable_sort(segments.begin(), segments.end(),
                     [](const Segment& a, const Segment& b) { return a.addr < b.addr; });
    std::vector<Segment> merged;
    for (Segment& s : segments) {
        if (!merged.empty() && merged.back().addr + merged.back().data.size() == s.addr &&
            memory_type(merged.back().addr, options) == memory_type(s.addr, options)) {
            merged.back().data.insert(merged.back().data.end(), s.data.begin(), s.data.end());
        } else {
            merged.push_back(std::move(s));
        }
    }
    segments = std::move(merged);
    std::vector<Segment> flash, ram;
    for (const Segment& s : segments) (is_flash_addr(s.addr, options) ? flash : ram).push_back(s);
    for (std::size_t i = 1; i < flash.size(); ++i) {
        if (flash[i].addr / kIromAlign == flash[i - 1].addr / kIromAlign) {
            error = "два сегмента во флеш-странице 64 КБ по адресу " + std::to_string(flash[i].addr);
            return false;
        }
    }

    Writer w;
    w.out.push_back(kImageMagic);
    w.out.push_back(0); // segment count, written at the end
    w.out.push_back(options.flash_mode);
    w.out.push_back(options.flash_size_freq);
    w.u32(entry);

    // Extended header: wp pin disabled, drive strengths left at zero, digest appended.
    // Fields: wp pin, 3 drive bytes, chip id (2), min rev, min rev full (2), max rev full (2, 0xFFFF), 4 pad, digest flag.
    const std::uint8_t ext[16] = {kWpPinDisabled, 0, 0, 0, 0, 0, 0,
                                  static_cast<std::uint8_t>(options.min_rev_full),
                                  static_cast<std::uint8_t>(options.min_rev_full >> 8),
                                  static_cast<std::uint8_t>(options.max_rev_full),
                                  static_cast<std::uint8_t>(options.max_rev_full >> 8), 0, 0, 0, 0, 1};
    w.bytes(ext, sizeof ext);

    if (options.elf_sha256_offset != 0 && options.elf_sha256.size() == 32) {
        w.sha_at = options.elf_sha256_offset;
        w.sha = options.elf_sha256;
    }
    std::size_t total = 0;
    while (!flash.empty()) {
        const std::int64_t pad = alignment_data_needed(flash.front(), w.tell());
        if (pad > 0) {
            Segment pseg;
            if (!ram.empty() && pad > static_cast<std::int64_t>(kSegHeaderLen)) {
                // Pad with the start of the first RAM segment, so the padding costs no extra bytes.
                Segment& first = ram.front();
                const std::size_t n = std::min(static_cast<std::size_t>(pad), first.data.size());
                pseg.addr = first.addr;
                pseg.data.assign(first.data.begin(), first.data.begin() + static_cast<std::ptrdiff_t>(n));
                first.data.erase(first.data.begin(), first.data.begin() + static_cast<std::ptrdiff_t>(n));
                first.addr += static_cast<std::uint32_t>(n);
                if (first.data.empty()) ram.erase(ram.begin());
            } else {
                pseg.addr = 0;
                pseg.data.assign(static_cast<std::size_t>(pad), 0);
            }
            w.segment(pseg);
            ++total;
        } else {
            if ((w.tell() + kSegHeaderLen) % kIromAlign != flash.front().addr % kIromAlign) {
                error = "сегмент по адресу " + std::to_string(flash.front().addr) + " не выравнивается по странице";
                return false;
            }
            w.flash_segment(flash.front());
            flash.erase(flash.begin());
            ++total;
        }
    }
    for (const Segment& s : ram) {
        w.segment(s);
        ++total;
    }
    if (w.sha_misplaced) {
        error = "ELF SHA-256 не помещается в сегмент по смещению " + std::to_string(options.elf_sha256_offset);
        return false;
    }

    // Checksum byte in the last byte of a 16-byte block.
    while (w.tell() % 16 != 15) w.out.push_back(0);
    w.out.push_back(w.checksum);

    w.out[1] = static_cast<std::uint8_t>(total);
    std::uint8_t digest[32];
    Sha256 sha;
    sha.update(w.out.data(), w.out.size());
    sha.finish(digest);
    w.bytes(digest, sizeof digest);

    out = std::move(w.out);
    return true;
}

} // namespace esp

namespace esp {

bool file_sha256(const std::string& path, std::vector<std::uint8_t>& digest, std::string& error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "не открыт файл: " + path;
        return false;
    }
    const std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::uint8_t out[32];
    Sha256 sha;
    sha.update(data.data(), data.size());
    sha.finish(out);
    digest.assign(out, out + 32);
    return true;
}

} // namespace esp
