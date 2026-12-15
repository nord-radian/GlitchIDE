#include "esp_loader.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <thread>

#ifndef _WIN32
#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <unistd.h>
#include <sys/ioctl.h>
#endif

namespace esp {
namespace loader {

namespace {

void sleep_ms(int ms) {
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

// ---- MD5 (RFC 1321), used only to verify what the ROM wrote ----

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
            w[i] = static_cast<std::uint32_t>(msg[p]) | (static_cast<std::uint32_t>(msg[p + 1]) << 8) |
                   (static_cast<std::uint32_t>(msg[p + 2]) << 16) | (static_cast<std::uint32_t>(msg[p + 3]) << 24);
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

std::uint32_t le32(const std::vector<std::uint8_t>& v, std::size_t at) {
    return static_cast<std::uint32_t>(v[at]) | (static_cast<std::uint32_t>(v[at + 1]) << 8) |
           (static_cast<std::uint32_t>(v[at + 2]) << 16) | (static_cast<std::uint32_t>(v[at + 3]) << 24);
}

void put_le32(std::vector<std::uint8_t>& v, std::uint32_t x) {
    v.push_back(static_cast<std::uint8_t>(x));
    v.push_back(static_cast<std::uint8_t>(x >> 8));
    v.push_back(static_cast<std::uint8_t>(x >> 16));
    v.push_back(static_cast<std::uint8_t>(x >> 24));
}

bool load_file(const std::string& path, std::vector<std::uint8_t>& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

#ifndef _WIN32

speed_t baud_speed(int baud) {
    switch (baud) {
        case 9600: return B9600;
        case 19200: return B19200;
        case 38400: return B38400;
        case 57600: return B57600;
        case 115200: return B115200;
        case 230400: return B230400;
        case 460800: return B460800;
        case 921600: return B921600;
        default: return B115200;
    }
}

// The serial port to the chip's UART bridge, in raw 8N1 mode.
class Port {
public:
    ~Port() { close(); }

    bool open(const std::string& path, int baud, std::string& error) {
        close();
        fd_ = ::open(path.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK);
        if (fd_ < 0) {
            error = "не открыт порт " + path + ": " + std::strerror(errno);
            return false;
        }
        termios tio{};
        if (tcgetattr(fd_, &tio) != 0) {
            error = "порт " + path + " не поддерживает настройки терминала: " + std::strerror(errno);
            close();
            return false;
        }
        cfmakeraw(&tio);
        tio.c_cflag |= CLOCAL | CREAD;
        tio.c_cflag &= ~(CRTSCTS | CSTOPB | PARENB);
        tio.c_cflag = (tio.c_cflag & ~CSIZE) | CS8;
        tio.c_cc[VMIN] = 0;
        tio.c_cc[VTIME] = 0;
        cfsetispeed(&tio, baud_speed(baud));
        cfsetospeed(&tio, baud_speed(baud));
        if (tcsetattr(fd_, TCSANOW, &tio) != 0) {
            error = "не настроен порт " + path + ": " + std::strerror(errno);
            close();
            return false;
        }
        tcflush(fd_, TCIOFLUSH);
        return true;
    }

    void close() {
        if (fd_ >= 0) ::close(fd_);
        fd_ = -1;
    }

    bool write_bytes(const std::uint8_t* data, std::size_t size) {
        std::size_t done = 0;
        while (done < size) {
            pollfd p{fd_, POLLOUT, 0};
            if (::poll(&p, 1, 1000) <= 0) return false;
            const ssize_t n = ::write(fd_, data + done, size - done);
            if (n < 0) {
                if (errno == EAGAIN || errno == EINTR) continue;
                return false;
            }
            done += static_cast<std::size_t>(n);
        }
        return true;
    }

    // Bytes read within the timeout, 0 on timeout, negative on error.
    int read_bytes(std::uint8_t* data, std::size_t size, int timeout_ms) {
        pollfd p{fd_, POLLIN, 0};
        const int ready = ::poll(&p, 1, timeout_ms);
        if (ready <= 0) return 0;
        const ssize_t n = ::read(fd_, data, size);
        if (n < 0) return (errno == EAGAIN || errno == EINTR) ? 0 : -1;
        return static_cast<int>(n);
    }

    void drain() { tcflush(fd_, TCIFLUSH); }

    bool set_modem(bool dtr, bool rts) {
        int bits = 0;
        if (ioctl(fd_, TIOCMGET, &bits) != 0) return false;
        bits = dtr ? (bits | TIOCM_DTR) : (bits & ~TIOCM_DTR);
        bits = rts ? (bits | TIOCM_RTS) : (bits & ~TIOCM_RTS);
        return ioctl(fd_, TIOCMSET, &bits) == 0;
    }

private:
    int fd_ = -1;
};

#else

#include <windows.h>

class Port {
public:
    ~Port() { close(); }

    bool open(const std::string& path, int baud, std::string& error) {
        close();
        std::string dev = path;
        if (dev.rfind("\\\\.\\", 0) != 0 && (dev.rfind("COM", 0) == 0 || dev.rfind("com", 0) == 0)) dev = "\\\\.\\" + dev;
        HANDLE h = CreateFileA(dev.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) { error = "не открыт порт " + path; return false; }
        DCB dcb{}; dcb.DCBlength = sizeof(dcb);
        if (!GetCommState(h, &dcb)) { CloseHandle(h); error = "не получено состояние порта " + path; return false; }
        dcb.BaudRate = (DWORD)baud; dcb.ByteSize = 8; dcb.Parity = NOPARITY; dcb.StopBits = ONESTOPBIT;
        dcb.fBinary = TRUE; dcb.fDtrControl = DTR_CONTROL_ENABLE; dcb.fRtsControl = RTS_CONTROL_ENABLE;
        dcb.fOutxCtsFlow = FALSE; dcb.fOutxDsrFlow = FALSE; dcb.fOutX = FALSE; dcb.fInX = FALSE;
        if (!SetCommState(h, &dcb)) { CloseHandle(h); error = "не настроен порт " + path; return false; }
        COMMTIMEOUTS to{}; to.ReadIntervalTimeout = 50; to.ReadTotalTimeoutConstant = 50; to.ReadTotalTimeoutMultiplier = 0;
        to.WriteTotalTimeoutConstant = 1000; to.WriteTotalTimeoutMultiplier = 0;
        SetCommTimeouts(h, &to);
        PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR);
        h_ = h;
        return true;
    }

    void close() {
        if (h_ && h_ != INVALID_HANDLE_VALUE) CloseHandle(static_cast<HANDLE>(h_));
        h_ = nullptr;
    }

    bool write_bytes(const std::uint8_t* data, std::size_t size) {
        if (!h_) return false;
        std::size_t done = 0;
        while (done < size) {
            DWORD n = 0;
            if (!WriteFile(static_cast<HANDLE>(h_), data + done, (DWORD)(size - done), &n, nullptr) || n == 0) return false;
            done += n;
        }
        return true;
    }

    int read_bytes(std::uint8_t* data, std::size_t size, int timeout_ms) {
        if (!h_) return -1;
        COMMTIMEOUTS to{};
        to.ReadIntervalTimeout = 1;
        to.ReadTotalTimeoutConstant = (DWORD)timeout_ms;
        to.ReadTotalTimeoutMultiplier = 0;
        SetCommTimeouts(static_cast<HANDLE>(h_), &to);
        DWORD n = 0;
        if (!ReadFile(static_cast<HANDLE>(h_), data, (DWORD)size, &n, nullptr)) return -1;
        return static_cast<int>(n);
    }

    void drain() {
        if (h_) PurgeComm(static_cast<HANDLE>(h_), PURGE_RXCLEAR);
    }

    bool set_modem(bool dtr, bool rts) {
        if (!h_) return false;
        EscapeCommFunction(static_cast<HANDLE>(h_), dtr ? SETDTR : CLRDTR);
        EscapeCommFunction(static_cast<HANDLE>(h_), rts ? SETRTS : CLRRTS);
        return true;
    }

private:
    void* h_ = nullptr;
};

#endif

int now_ms() {
    using namespace std::chrono;
    return static_cast<int>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

// One SLIP frame from the port, with a deadline for the whole packet.
bool read_packet(Port& port, int timeout_ms, std::vector<std::uint8_t>& out) {
    const int deadline = now_ms() + timeout_ms;
    std::vector<std::uint8_t> raw;
    bool in_frame = false;
    std::uint8_t buffer[256];
    while (now_ms() < deadline) {
        const int left = std::max(1, deadline - now_ms());
        const int n = port.read_bytes(buffer, sizeof buffer, left);
        if (n < 0) return false;
        for (int i = 0; i < n; ++i) {
            const std::uint8_t b = buffer[i];
            if (b == 0xC0) {
                if (in_frame && !raw.empty()) {
                    std::vector<std::uint8_t> decoded;
                    if (!slip_decode(raw, decoded)) return false;
                    out = std::move(decoded);
                    return true;
                }
                in_frame = true;
                raw.clear();
            } else if (in_frame) {
                raw.push_back(b);
            }
        }
    }
    return false;
}

bool command(Port& port, std::uint8_t op, const std::vector<std::uint8_t>& data, std::uint32_t chk,
             int timeout_ms, Response& response) {
    const std::vector<std::uint8_t> frame = slip_encode(command_packet(op, data, chk));
    if (!port.write_bytes(frame.data(), frame.size())) return false;
    const int deadline = now_ms() + timeout_ms;
    for (;;) {
        const int left = deadline - now_ms();
        if (left <= 0) return false;
        std::vector<std::uint8_t> packet;
        if (!read_packet(port, left, packet)) continue;
        Response r;
        if (!parse_response(packet, r)) continue;
        if (r.op != op) continue;
        response = r;
        return true;
    }
}

bool sync(Port& port, const job::Log& log) {
    std::vector<std::uint8_t> data{0x07, 0x07, 0x12, 0x20};
    data.insert(data.end(), 32, 0x55);
    for (int attempt = 0; attempt < 7; ++attempt) {
        port.drain();
        Response r;
        if (command(port, kCmdSync, data, 0, 200, r)) {
            // The ROM answers a sync with several more sync responses; drop them.
            std::vector<std::uint8_t> junk;
            while (read_packet(port, 60, junk)) {
            }
            log("ESP32: загрузчик отвечает");
            return true;
        }
        sleep_ms(50);
    }
    return false;
}

bool enter_bootloader(Port& port, const job::Log& log) {
    // The same DTR/RTS pulse train as esptool's "unix tight" reset:
    // DTR drives IO0, RTS drives EN (inverted by the board's transistors).
    port.set_modem(false, false);
    port.set_modem(true, true);
    port.set_modem(false, true); // IO0 high, EN low: chip held in reset
    sleep_ms(100);
    port.set_modem(true, false); // IO0 low, EN high: boot from the ROM loader
    sleep_ms(50);
    port.set_modem(false, false);
    sleep_ms(50);
    return sync(port, log);
}

void leave_bootloader(Port& port, bool run) {
    if (run) {
        port.set_modem(false, true); // EN low
        sleep_ms(100);
        port.set_modem(false, false); // EN high: chip restarts
        sleep_ms(50);
    }
}

std::string hex32(std::uint32_t value) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "%08x", value);
    return std::string(buf);
}

bool flash_region(Port& port, std::uint32_t address, std::vector<std::uint8_t> image,
                  bool verify, const job::Log& log) {
    // The ROM loader writes only from sector boundaries: pad the front with 0xFF.
    const std::uint32_t head = address % kFlashSectorSize;
    address -= head;
    if (head > 0) image.insert(image.begin(), head, 0xFF);
    while (image.size() % 4 != 0) image.push_back(0xFF);

    const std::uint32_t size = static_cast<std::uint32_t>(image.size());
    const std::uint32_t blocks = (size + kFlashBlockSize - 1) / kFlashBlockSize;

    std::vector<std::uint8_t> begin;
    put_le32(begin, size);
    put_le32(begin, blocks);
    put_le32(begin, kFlashBlockSize);
    put_le32(begin, address);
    Response r;
    if (!command(port, kCmdFlashBegin, begin, 0, 20000, r) || !status_ok(r)) {
        log("ESP32: загрузчик не принял начало записи");
        return false;
    }

    for (std::uint32_t seq = 0; seq < blocks; ++seq) {
        if (job::stop_requested()) {
            log("ESP32: запись остановлена");
            return false;
        }
        const std::size_t from = static_cast<std::size_t>(seq) * kFlashBlockSize;
        const std::size_t to = std::min<std::size_t>(from + kFlashBlockSize, image.size());
        const std::vector<std::uint8_t> block(image.begin() + static_cast<long>(from),
                                              image.begin() + static_cast<long>(to));
        std::vector<std::uint8_t> payload;
        put_le32(payload, static_cast<std::uint32_t>(block.size()));
        put_le32(payload, seq);
        put_le32(payload, 0);
        put_le32(payload, 0);
        payload.insert(payload.end(), block.begin(), block.end());

        bool written = false;
        for (int attempt = 0; attempt < 2 && !written; ++attempt) {
            Response ack;
            written = command(port, kCmdFlashData, payload, checksum(block), 2000, ack) && status_ok(ack);
        }
        if (!written) {
            log("ESP32: блок " + std::to_string(seq) + " не записан");
            return false;
        }
    }

    if (verify) {
        const std::string expected = md5_hex(image);
        std::vector<std::uint8_t> md5_data;
        put_le32(md5_data, address);
        put_le32(md5_data, size);
        put_le32(md5_data, 0);
        put_le32(md5_data, 0);
        Response r;
        if (!command(port, kCmdFlashMd5, md5_data, 0, 6000, r) || !status_ok(r, 32)) {
            log("ESP32: проверка MD5 не выполнена");
            return false;
        }
        std::string actual(r.data.begin(), r.data.begin() + std::min<std::size_t>(32, r.data.size()));
        for (char& c : actual) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (actual != expected) {
            log("ESP32: MD5 не совпал: в чипе " + actual + ", ожидалось " + expected);
            return false;
        }
    }
    log("ESP32: записано " + std::to_string(size) + " байт по адресу 0x" + hex32(address));
    return true;
}

} // namespace

std::vector<std::uint8_t> slip_encode(const std::vector<std::uint8_t>& packet) {
    std::vector<std::uint8_t> out{0xC0};
    for (const std::uint8_t b : packet) {
        if (b == 0xC0) {
            out.push_back(0xDB);
            out.push_back(0xDC);
        } else if (b == 0xDB) {
            out.push_back(0xDB);
            out.push_back(0xDD);
        } else {
            out.push_back(b);
        }
    }
    out.push_back(0xC0);
    return out;
}

bool slip_decode(const std::vector<std::uint8_t>& framed, std::vector<std::uint8_t>& packet) {
    std::vector<std::uint8_t> out;
    bool escape = false;
    for (const std::uint8_t b : framed) {
        if (b == 0xC0) continue;
        if (escape) {
            if (b == 0xDC) out.push_back(0xC0);
            else if (b == 0xDD) out.push_back(0xDB);
            else return false;
            escape = false;
        } else if (b == 0xDB) {
            escape = true;
        } else {
            out.push_back(b);
        }
    }
    if (escape) return false;
    packet = std::move(out);
    return true;
}

std::uint32_t checksum(const std::vector<std::uint8_t>& data, std::uint32_t state) {
    for (const std::uint8_t b : data) state ^= b;
    return state;
}

std::vector<std::uint8_t> command_packet(std::uint8_t op, const std::vector<std::uint8_t>& data,
                                        std::uint32_t chk) {
    std::vector<std::uint8_t> out{0x00, op, static_cast<std::uint8_t>(data.size() & 0xFF),
                                 static_cast<std::uint8_t>(data.size() >> 8)};
    put_le32(out, chk);
    out.insert(out.end(), data.begin(), data.end());
    return out;
}

bool parse_response(const std::vector<std::uint8_t>& packet, Response& out) {
    if (packet.size() < 8 || packet[0] != 0x01) return false;
    out.op = packet[1];
    out.value = le32(packet, 4);
    out.data.assign(packet.begin() + 8, packet.end());
    return true;
}

bool status_ok(const Response& response, std::size_t data_len) {
    return response.data.size() >= data_len + 2 && response.data[data_len] == 0;
}

std::string md5_hex(const std::vector<std::uint8_t>& data) {
    const auto digest = md5(data);
    static const char* hex = "0123456789abcdef";
    std::string out;
    for (const std::uint8_t b : digest) {
        out += hex[b >> 4];
        out += hex[b & 0xF];
    }
    return out;
}

int flash(const Options& options, const job::Log& log) {
    if (options.port.empty()) {
        log("ESP32: не выбран порт. Подключите плату и укажите порт в настройках.");
        return -1;
    }
    if (options.parts.empty()) {
        log("ESP32: нет образов для прошивки");
        return -1;
    }
    Port port;
    std::string error;
    if (!port.open(options.port, 115200, error)) {
        log(error);
        return -1;
    }
    log("ESP32: порт " + options.port + ", 115200 8N1");
    if (options.baud > 115200) {
        log("ESP32: смена скорости пока не поддерживается, работаем на 115200");
    }
    if (!enter_bootloader(port, log)) {
        log("ESP32: загрузчик не ответил. Проверьте порт, питание и режим загрузки платы.");
        leave_bootloader(port, true);
        return -1;
    }

    bool ok = true;
    for (const auto& [address, file] : options.parts) {
        if (job::stop_requested()) {
            log("ESP32: прошивка остановлена");
            ok = false;
            break;
        }
        std::vector<std::uint8_t> image;
        if (!load_file(file, image)) {
            log("ESP32: не прочитан файл " + file);
            ok = false;
            break;
        }
        if (image.empty()) continue;
        log("ESP32: запись " + file);
        if (!flash_region(port, static_cast<std::uint32_t>(address), std::move(image), options.verify, log)) {
            ok = false;
            break;
        }
    }

    if (ok) {
        // FLASH_BEGIN(0, 0) + FLASH_END is how the ROM loader is told to restart.
        std::vector<std::uint8_t> begin;
        put_le32(begin, 0);
        put_le32(begin, 0);
        put_le32(begin, kFlashBlockSize);
        put_le32(begin, 0);
        Response r;
        if (command(port, kCmdFlashBegin, begin, 0, 3000, r) && status_ok(r)) {
            std::vector<std::uint8_t> end;
            put_le32(end, options.reset ? 0 : 1);
            if (!command(port, kCmdFlashEnd, end, 0, 3000, r) || !status_ok(r)) {
                log("ESP32: загрузчик не подтвердил конец записи");
            }
        }
    }
    if (!ok) leave_bootloader(port, true);
    port.close();
    return ok ? 0 : -1;
}

} // namespace loader
} // namespace esp
