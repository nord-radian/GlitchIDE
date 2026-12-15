#pragma once

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace proc {

// A long-lived child process: its stdout and stderr are read in background
// threads, its stdin can be written to, and its whole process group is stopped.
// Windows: start() fails with an explanation until WIN-1 is done.
class Child {
public:
    ~Child() { stop(); }
    Child() = default;
    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;

    // `raw_output`: stdout is kept as bytes for protocols with their own framing
    // (LSP) and read with take_output() instead of take_lines(); stderr is dropped.
    bool start(const std::vector<std::string>& argv, const std::string& cwd = {}, bool raw_output = false);
    bool running();
    bool write_line(const std::string& line); // stdin, adds '\n'
    std::vector<std::string> take_lines();    // stdout and stderr lines, called from the UI thread
    std::string take_output();               // raw stdout bytes when started with raw_output
    // Sends SIGTERM to the process group, SIGKILL after grace_ms if it is still alive.
    void stop(int grace_ms = 1500);
    int exit_code();                          // -1 while running or when the process did not exit normally
    const std::string& error() const { return error_; }

private:
    void reap(bool block);
#ifdef _WIN32
    void read_pipe(void* handle, bool is_stdout);
    void* in_handle_ = nullptr;   // HANDLE
    void* out_handle_ = nullptr;  // HANDLE
    void* err_handle_ = nullptr;  // HANDLE
    void* proc_handle_ = nullptr; // HANDLE
    unsigned long pid_ = 0;
#else
    void read_pipe(int fd);
    long pid_ = -1;
    int in_fd_ = -1;
    int out_fd_ = -1;
    int err_fd_ = -1;
#endif
    void close_stdin();

    bool reaped_ = true;
    int exit_code_ = -1;
    std::string error_;
    std::atomic<bool> stop_readers_{false};
    std::thread out_thread_;
    std::thread err_thread_;
    std::mutex mutex_;
    std::vector<std::string> lines_;
    bool raw_output_ = false;
    std::string raw_;
};

} // namespace proc
