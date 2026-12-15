#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace serial {

using TimePoint = std::chrono::system_clock::time_point;

// "ЧЧ:ММ:СС.ммм" in local time, used by the monitor window as a line prefix.
std::string format_timestamp(TimePoint at);

// The text line sent to the device: CR LF after the text, without line breaks inside it.
std::string format_line(const std::string& text);

// Lines of the device log. The oldest lines are dropped above max_lines.
// Each line keeps the moment it came in, so the timestamp does not depend on drawing.
class Log {
public:
    static constexpr std::size_t kDefaultMaxLines = 2000;

    explicit Log(std::size_t max_lines = kDefaultMaxLines) : max_lines_(max_lines) {}
    // Stamps the line with the current time.
    void add(std::string line);
    // Stamps the line with the moment it was received (or logged).
    void add(std::string line, TimePoint at);
    void clear() {
        lines_.clear();
        times_.clear();
    }
    std::size_t size() const { return lines_.size(); }
    std::size_t max_lines() const { return max_lines_; }
    const std::deque<std::string>& lines() const { return lines_; }
    // Parallel to lines(): times()[i] belongs to lines()[i].
    const std::deque<TimePoint>& times() const { return times_; }

private:
    std::size_t max_lines_;
    std::deque<std::string> lines_;
    std::deque<TimePoint> times_;
};

// One line taken from the port with the moment the reader saw it.
struct ReceivedLine {
    std::string text;
    TimePoint at;
};

// A serial port opened with 8N1 and no flow control. Received bytes are split into
// lines by a reader thread; the UI takes them with take_lines() or take_received().
class Port {
public:
    Port() = default;
    ~Port() { close(); }
    Port(const Port&) = delete;
    Port& operator=(const Port&) = delete;

    bool open(const std::string& path, int baud, std::string& error);
    // Stops the reader thread and waits for it: returns within about 100 ms.
    void close();
    bool is_open() const;
    // True after the reader lost the device (unplugged, I/O error). Call close() then.
    bool lost() const { return lost_; }

    bool write_line(const std::string& text, std::string& error);
    // Complete lines received since the last call, without CR/LF.
    std::vector<std::string> take_lines();
    // Same as take_lines(), but with the arrival time of every line.
    std::vector<ReceivedLine> take_received();

private:
#ifdef _WIN32
    void reader(void* handle);
    void* handle_ = nullptr;
#else
    void reader(int fd);
    int fd_ = -1;
#endif
    void push_line(std::string line);

    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> lost_{false};
    std::mutex mutex_;
    std::vector<ReceivedLine> pending_; // guarded by mutex_
};

} // namespace serial
