#include "serial_monitor.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>

#ifndef _WIN32
#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <unistd.h>

#include <cerrno>
#endif

namespace serial {

namespace {

constexpr std::size_t kMaxLineLen = 1024;

bool is_printable(unsigned char c) {
    return c == '\t' || (c >= 0x20 && c != 0x7f);
}

} // namespace

std::string format_timestamp(TimePoint at) {
    const std::time_t seconds = std::chrono::system_clock::to_time_t(at);
    long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(at.time_since_epoch()).count() % 1000;
    if (ms < 0) ms += 1000;
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &seconds);
#else
    localtime_r(&seconds, &tm);
#endif
    char buf[16];
    std::snprintf(buf, sizeof buf, "%02d:%02d:%02d.%03lld", tm.tm_hour, tm.tm_min, tm.tm_sec, ms);
    return buf;
}

std::string format_line(const std::string& text) {
    std::string out;
    out.reserve(text.size() + 2);
    for (char c : text) {
        if (c != '\r' && c != '\n') out += c;
    }
    out += "\r\n";
    return out;
}

void Log::add(std::string line) {
    add(std::move(line), std::chrono::system_clock::now());
}

void Log::add(std::string line, TimePoint at) {
    lines_.push_back(std::move(line));
    times_.push_back(at);
    while (lines_.size() > max_lines_) {
        lines_.pop_front();
        times_.pop_front();
    }
}

void Port::push_line(std::string line) {
    std::lock_guard<std::mutex> lock(mutex_);
    pending_.push_back(ReceivedLine{std::move(line), std::chrono::system_clock::now()});
}

std::vector<ReceivedLine> Port::take_received() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<ReceivedLine> out;
    out.swap(pending_);
    return out;
}

std::vector<std::string> Port::take_lines() {
    std::vector<std::string> out;
    for (ReceivedLine& line : take_received()) out.push_back(std::move(line.text));
    return out;
}

#ifdef _WIN32

#include <windows.h>

bool Port::is_open() const { return handle_ != nullptr; }

static std::string win_err_serial() {
    const DWORD e = GetLastError();
    char* msg = nullptr;
    FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, e, 0, reinterpret_cast<LPSTR>(&msg), 0, nullptr);
    std::string out = std::to_string(e);
    if (msg) { out += ": "; out += msg; LocalFree(msg); }
    while (!out.empty() && (out.back()=='\n'||out.back()=='\r'||out.back()==' ')) out.pop_back();
    return out;
}

bool Port::open(const std::string& path, int baud, std::string& error) {
    close();
    std::string dev = path;
    if (dev.rfind("\\\\.\\", 0) != 0) {
        // COM10+ needs \\.\ prefix
        if (dev.rfind("COM", 0) == 0 || dev.rfind("com", 0) == 0) dev = "\\\\.\\" + dev;
    }
    HANDLE h = CreateFileA(dev.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) { error = win_err_serial(); return false; }

    DCB dcb{};
    dcb.DCBlength = sizeof(dcb);
    if (!GetCommState(h, &dcb)) { error = win_err_serial(); CloseHandle(h); return false; }
    dcb.BaudRate = (DWORD)baud;
    dcb.ByteSize = 8;
    dcb.Parity = NOPARITY;
    dcb.StopBits = ONESTOPBIT;
    dcb.fBinary = TRUE;
    dcb.fDtrControl = DTR_CONTROL_ENABLE;
    dcb.fRtsControl = RTS_CONTROL_ENABLE;
    dcb.fOutxCtsFlow = FALSE;
    dcb.fOutxDsrFlow = FALSE;
    dcb.fDsrSensitivity = FALSE;
    dcb.fOutX = FALSE;
    dcb.fInX = FALSE;
    if (!SetCommState(h, &dcb)) { error = win_err_serial(); CloseHandle(h); return false; }

    COMMTIMEOUTS to{};
    to.ReadIntervalTimeout = 50;
    to.ReadTotalTimeoutConstant = 50;
    to.ReadTotalTimeoutMultiplier = 0;
    to.WriteTotalTimeoutConstant = 2000;
    to.WriteTotalTimeoutMultiplier = 0;
    if (!SetCommTimeouts(h, &to)) { error = win_err_serial(); CloseHandle(h); return false; }
    PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR);

    stop_ = false;
    lost_ = false;
    handle_ = h;
    thread_ = std::thread([this, h] { reader(h); });
    return true;
}

void Port::close() {
    if (thread_.joinable()) {
        stop_ = true;
        thread_.join();
    }
    if (handle_) {
        CloseHandle(static_cast<HANDLE>(handle_));
        handle_ = nullptr;
    }
}

void Port::reader(void* handle) {
    std::string partial;
    char buf[256];
    while (!stop_) {
        DWORD n = 0;
        if (!ReadFile(static_cast<HANDLE>(handle), buf, sizeof(buf), &n, nullptr)) {
            if (stop_) break;
            lost_ = true;
            break;
        }
        if (n == 0) continue;
        for (DWORD i = 0; i < n; ++i) {
            const char c = buf[i];
            if (c == '\n') {
                push_line(std::move(partial));
                partial.clear();
            } else if (is_printable(static_cast<unsigned char>(c))) {
                partial += c;
                if (partial.size() >= kMaxLineLen) {
                    push_line(std::move(partial));
                    partial.clear();
                }
            }
        }
    }
}

bool Port::write_line(const std::string& text, std::string& error) {
    if (!handle_) { error = "порт закрыт"; return false; }
    const std::string data = format_line(text);
    DWORD written = 0;
    if (!WriteFile(static_cast<HANDLE>(handle_), data.data(), (DWORD)data.size(), &written, nullptr) || written != data.size()) {
        error = win_err_serial();
        return false;
    }
    return true;
}

#else

bool Port::is_open() const { return fd_ >= 0; }

namespace {

bool speed_of(int baud, speed_t& out) {
    switch (baud) {
        case 9600: out = B9600; return true;
        case 19200: out = B19200; return true;
        case 38400: out = B38400; return true;
        case 57600: out = B57600; return true;
        case 115200: out = B115200; return true;
        case 230400: out = B230400; return true;
        case 460800: out = B460800; return true;
        case 921600: out = B921600; return true;
        default: return false;
    }
}

} // namespace

bool Port::open(const std::string& path, int baud, std::string& error) {
    close();
    speed_t speed = B0;
    if (!speed_of(baud, speed)) {
        error = "скорость " + std::to_string(baud) + " не поддерживается";
        return false;
    }
    const int fd = ::open(path.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        error = std::strerror(errno);
        return false;
    }
    termios t{};
    if (tcgetattr(fd, &t) != 0) {
        error = std::strerror(errno);
        ::close(fd);
        return false;
    }
    // Raw 8N1 without flow control.
    t.c_cflag &= ~(CSIZE | PARENB | CSTOPB | CRTSCTS);
    t.c_cflag |= CS8 | CREAD | CLOCAL;
    t.c_iflag &= ~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON | IXOFF | IXANY);
    t.c_oflag &= ~OPOST;
    t.c_lflag &= ~(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
    cfsetispeed(&t, speed);
    cfsetospeed(&t, speed);
    if (tcsetattr(fd, TCSANOW, &t) != 0) {
        error = std::strerror(errno);
        ::close(fd);
        return false;
    }
    tcflush(fd, TCIOFLUSH);

    stop_ = false;
    lost_ = false;
    fd_ = fd;
    thread_ = std::thread([this, fd] { reader(fd); });
    return true;
}

void Port::close() {
    if (thread_.joinable()) {
        stop_ = true;
        thread_.join();
    }
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

void Port::reader(int fd) {
    std::string partial;
    char buf[256];
    while (!stop_) {
        pollfd p{fd, POLLIN, 0};
        const int ready = poll(&p, 1, 100);
        if (ready < 0) {
            if (errno == EINTR) continue;
            lost_ = true;
            break;
        }
        if (ready == 0) continue;
        const ssize_t n = read(fd, buf, sizeof buf);
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) continue;
        if (n <= 0) {
            lost_ = true;
            break;
        }
        for (ssize_t i = 0; i < n; ++i) {
            const char c = buf[i];
            if (c == '\n') {
                push_line(std::move(partial));
                partial.clear();
            } else if (is_printable(static_cast<unsigned char>(c))) {
                partial += c;
                if (partial.size() >= kMaxLineLen) {
                    push_line(std::move(partial));
                    partial.clear();
                }
            }
        }
    }
}

bool Port::write_line(const std::string& text, std::string& error) {
    if (fd_ < 0) {
        error = "порт закрыт";
        return false;
    }
    const std::string data = format_line(text);
    std::size_t done = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (done < data.size()) {
        const ssize_t n = ::write(fd_, data.data() + done, data.size() - done);
        if (n > 0) {
            done += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && errno != EAGAIN && errno != EINTR) {
            error = std::strerror(errno);
            return false;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            error = "устройство не принимает данные";
            return false;
        }
        pollfd p{fd_, POLLOUT, 0};
        poll(&p, 1, 100);
    }
    return true;
}

#endif

} // namespace serial
