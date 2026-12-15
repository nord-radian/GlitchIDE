#include "job.hpp"

#include <atomic>
#include <chrono>
#include <cstring>
#include <exception>
#include <mutex>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace job {

struct JobState {
    std::mutex mutex;
    std::vector<std::string> lines;
    std::atomic<bool> running{false};
    std::atomic<int> exit_code{-1};
    std::atomic<bool> cancel{false};
    std::atomic<bool> timed_out{false};
    int timeout_s = 0;
    std::chrono::steady_clock::time_point deadline{};
};

namespace {

using clock_type = std::chrono::steady_clock;

// The state of the job whose work runs in this thread.
thread_local JobState* current = nullptr;

// Passes complete lines from `partial` to `log`; the rest stays in `partial`.
void feed(std::string& partial, const char* data, std::size_t size, const Log& log) {
    partial.append(data, size);
    for (auto nl = partial.find('\n'); nl != std::string::npos; nl = partial.find('\n')) {
        std::string line = partial.substr(0, nl);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        log(line);
        partial.erase(0, nl + 1);
    }
}

} // namespace

bool stop_requested() {
    JobState* s = current;
    if (!s) return false;
    if (s->cancel) return true;
    if (s->timeout_s > 0 && clock_type::now() >= s->deadline) {
        s->timed_out = true;
        return true;
    }
    return false;
}

#ifdef _WIN32

namespace {

// A command runs as `cmd.exe /d /s /c "command"`, the same way _popen starts it.
// The process is put into a job object, so cancelling ends the whole tree.
int run_in_job(const std::string& command, const Log& log) {
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;
    HANDLE read_end = nullptr;
    HANDLE write_end = nullptr;
    if (!CreatePipe(&read_end, &write_end, &sa, 0)) {
        log("не удалось запустить: " + command);
        return -1;
    }
    SetHandleInformation(read_end, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileA("NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);

    STARTUPINFOA si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul ? nul : GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = write_end;
    si.hStdError = write_end;
    PROCESS_INFORMATION pi{};
    std::string line = "cmd.exe /d /s /c \"" + command + "\"";
    std::vector<char> cmdline(line.begin(), line.end());
    cmdline.push_back('\0');
    const BOOL created = CreateProcessA(nullptr, cmdline.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi);
    CloseHandle(write_end);
    if (!created) {
        CloseHandle(read_end);
        if (nul) CloseHandle(nul);
        log("не удалось запустить: " + command);
        return -1;
    }

    HANDLE job_object = CreateJobObjectA(nullptr, nullptr);
    if (job_object) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job_object, JobObjectExtendedLimitInformation, &limits, sizeof limits);
        AssignProcessToJobObject(job_object, pi.hProcess);
    }
    ResumeThread(pi.hThread);

    std::string partial;
    char buffer[4096];
    bool killed = false;
    for (;;) {
        if (!killed && stop_requested()) {
            log(current && current->timed_out ? "таймаут: процесс остановлен" : "операция отменена: процесс остановлен");
            killed = true;
            if (job_object) TerminateJobObject(job_object, 1);
            TerminateProcess(pi.hProcess, 1);
            break;
        }
        DWORD available = 0;
        if (!PeekNamedPipe(read_end, nullptr, 0, nullptr, &available, nullptr)) break;
        if (available == 0) {
            Sleep(20);
            continue;
        }
        DWORD read = 0;
        if (!ReadFile(read_end, buffer, sizeof buffer, &read, nullptr) || read == 0) break;
        feed(partial, buffer, read, log);
    }
    if (!partial.empty()) log(partial);

    WaitForSingleObject(pi.hProcess, 2000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (job_object) CloseHandle(job_object);
    CloseHandle(read_end);
    if (nul) CloseHandle(nul);
    if (killed) return -1;
    return static_cast<int>(code);
}

} // namespace

int run_command(const std::string& command, const Log& log) {
    return run_in_job(command, log);
}

namespace {

std::string win_quote_arg(const std::string& arg) {
    if (arg.empty()) return "\"\"";
    bool need = false;
    for (char c : arg) {
        if (c == ' ' || c == '\t' || c == '"' || c == '\n') {
            need = true;
            break;
        }
    }
    if (!need) return arg;
    std::string out = "\"";
    std::size_t bs = 0;
    for (char c : arg) {
        if (c == '\\') {
            ++bs;
            continue;
        }
        if (c == '"') {
            out.append(bs * 2 + 1, '\\');
            out.push_back('"');
            bs = 0;
            continue;
        }
        if (bs) {
            out.append(bs, '\\');
            bs = 0;
        }
        out.push_back(c);
    }
    if (bs) out.append(bs * 2, '\\');
    out.push_back('"');
    return out;
}

} // namespace

int run_argv(const std::vector<std::string>& argv, const Log& log, const std::string& cwd) {
    if (argv.empty() || argv[0].empty()) {
        log("не удалось запустить: пустая команда");
        return -1;
    }
    std::string cmdline_str;
    for (std::size_t i = 0; i < argv.size(); ++i) {
        if (i) cmdline_str += ' ';
        cmdline_str += win_quote_arg(argv[i]);
    }

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;
    HANDLE read_end = nullptr;
    HANDLE write_end = nullptr;
    if (!CreatePipe(&read_end, &write_end, &sa, 0)) {
        log("не удалось запустить: " + argv[0]);
        return -1;
    }
    SetHandleInformation(read_end, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileA("NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);

    STARTUPINFOA si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul ? nul : GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = write_end;
    si.hStdError = write_end;
    PROCESS_INFORMATION pi{};
    std::vector<char> cmdline(cmdline_str.begin(), cmdline_str.end());
    cmdline.push_back('\0');
    const BOOL created = CreateProcessA(nullptr, cmdline.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr,
                                        cwd.empty() ? nullptr : cwd.c_str(), &si, &pi);
    CloseHandle(write_end);
    if (!created) {
        CloseHandle(read_end);
        if (nul) CloseHandle(nul);
        log("не удалось запустить: " + argv[0]);
        return -1;
    }

    HANDLE job_object = CreateJobObjectA(nullptr, nullptr);
    if (job_object) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job_object, JobObjectExtendedLimitInformation, &limits, sizeof limits);
        AssignProcessToJobObject(job_object, pi.hProcess);
    }
    ResumeThread(pi.hThread);

    std::string partial;
    char buffer[4096];
    bool killed = false;
    for (;;) {
        if (!killed && stop_requested()) {
            log(current && current->timed_out ? "таймаут: процесс остановлен" : "операция отменена: процесс остановлен");
            killed = true;
            if (job_object) TerminateJobObject(job_object, 1);
            TerminateProcess(pi.hProcess, 1);
            break;
        }
        DWORD available = 0;
        if (!PeekNamedPipe(read_end, nullptr, 0, nullptr, &available, nullptr)) break;
        if (available == 0) {
            Sleep(20);
            continue;
        }
        DWORD read = 0;
        if (!ReadFile(read_end, buffer, sizeof buffer, &read, nullptr) || read == 0) break;
        feed(partial, buffer, read, log);
    }
    if (!partial.empty()) log(partial);

    WaitForSingleObject(pi.hProcess, 2000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (job_object) CloseHandle(job_object);
    CloseHandle(read_end);
    if (nul) CloseHandle(nul);
    if (killed) return -1;
    return static_cast<int>(code);
}

#else

int run_command(const std::string& command, const Log& log) {
    int fds[2];
    if (pipe(fds) != 0) {
        log("не удалось запустить: " + command);
        return -1;
    }
    const pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        log("не удалось запустить: " + command);
        return -1;
    }
    if (pid == 0) {
        // Own process group: a cancel or timeout stops the shell and everything it started.
        setpgid(0, 0);
        dup2(fds[1], STDOUT_FILENO);
        dup2(fds[1], STDERR_FILENO);
        close(fds[0]);
        close(fds[1]);
        const int null_fd = open("/dev/null", O_RDONLY);
        if (null_fd >= 0) {
            dup2(null_fd, STDIN_FILENO);
            close(null_fd);
        }
        execl("/bin/sh", "sh", "-c", command.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }
    setpgid(pid, pid); // the same as in the child, in case a stop comes first
    close(fds[1]);
    const int fd = fds[0];

    std::string partial;
    char buffer[4096];
    bool killed = false;
    clock_type::time_point kill_at{};
    for (;;) {
        if (!killed && stop_requested()) {
            log(current && current->timed_out ? "таймаут: процесс остановлен" : "операция отменена: процесс остановлен");
            killed = true;
            kill(-pid, SIGTERM);
            kill_at = clock_type::now() + std::chrono::milliseconds(300);
        }
        if (killed && clock_type::now() >= kill_at) {
            kill(-pid, SIGKILL);
            break;
        }
        pollfd p{fd, POLLIN, 0};
        const int ready = poll(&p, 1, 50);
        if (ready < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (ready == 0) continue;
        const ssize_t n = read(fd, buffer, sizeof buffer);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            break;
        }
        if (n == 0) break;
        feed(partial, buffer, static_cast<std::size_t>(n), log);
    }
    close(fd);
    if (!partial.empty()) log(partial);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    if (killed) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

int run_argv(const std::vector<std::string>& argv, const Log& log, const std::string& cwd) {
    if (argv.empty() || argv[0].empty()) {
        log("не удалось запустить: пустая команда");
        return -1;
    }
    int fds[2];
    if (pipe(fds) != 0) {
        log("не удалось запустить: " + argv[0]);
        return -1;
    }
    int errpipe[2];
    if (pipe(errpipe) != 0) {
        close(fds[0]);
        close(fds[1]);
        log("не удалось запустить: " + argv[0]);
        return -1;
    }
    fcntl(errpipe[1], F_SETFD, FD_CLOEXEC);
    const pid_t pid = fork();
    if (pid < 0) {
        const int e = errno;
        close(errpipe[0]);
        close(errpipe[1]);
        close(fds[0]);
        close(fds[1]);
        log("не удалось запустить: " + argv[0] + " (" + std::strerror(e) + ")");
        return -1;
    }
    if (pid == 0) {
        setpgid(0, 0);
        dup2(fds[1], STDOUT_FILENO);
        dup2(fds[1], STDERR_FILENO);
        close(fds[0]);
        close(fds[1]);
        close(errpipe[0]);
        const int null_fd = open("/dev/null", O_RDONLY);
        if (null_fd >= 0) {
            dup2(null_fd, STDIN_FILENO);
            close(null_fd);
        }
        if (!cwd.empty()) {
            if (chdir(cwd.c_str()) != 0) {
                const int e = errno;
                (void)write(errpipe[1], &e, sizeof e);
                close(errpipe[1]);
                _exit(127);
            }
        }
        std::vector<char*> args;
        args.reserve(argv.size() + 1);
        for (const std::string& a : argv) args.push_back(const_cast<char*>(a.c_str()));
        args.push_back(nullptr);
        execvp(args[0], args.data());
        const int e = errno;
        (void)write(errpipe[1], &e, sizeof e);
        close(errpipe[1]);
        _exit(127);
    }
    setpgid(pid, pid);
    close(fds[1]);
    close(errpipe[1]);
    const int fd = fds[0];

    int exec_errno = 0;
    {
        char buf[sizeof exec_errno];
        const ssize_t n = read(errpipe[0], buf, sizeof buf);
        if (n == static_cast<ssize_t>(sizeof exec_errno)) std::memcpy(&exec_errno, buf, sizeof exec_errno);
    }
    close(errpipe[0]);
    if (exec_errno != 0) {
        close(fd);
        int status = 0;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
        log("не удалось запустить: " + argv[0]);
        return -1;
    }

    std::string partial;
    char buffer[4096];
    bool killed = false;
    clock_type::time_point kill_at{};
    for (;;) {
        if (!killed && stop_requested()) {
            log(current && current->timed_out ? "таймаут: процесс остановлен" : "операция отменена: процесс остановлен");
            killed = true;
            kill(-pid, SIGTERM);
            kill_at = clock_type::now() + std::chrono::milliseconds(300);
        }
        if (killed && clock_type::now() >= kill_at) {
            kill(-pid, SIGKILL);
            break;
        }
        pollfd p{fd, POLLIN, 0};
        const int ready = poll(&p, 1, 50);
        if (ready < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (ready == 0) continue;
        const ssize_t n = read(fd, buffer, sizeof buffer);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            break;
        }
        if (n == 0) break;
        feed(partial, buffer, static_cast<std::size_t>(n), log);
    }
    close(fd);
    if (!partial.empty()) log(partial);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    if (killed) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

#endif

bool Job::start(Work work, int timeout_s) {
    if (running()) return false;
    wait();
    state_ = std::make_shared<JobState>();
    state_->timeout_s = timeout_s;
    state_->deadline = clock_type::now() + std::chrono::seconds(timeout_s);
    state_->running = true;
    thread_ = std::thread([state = state_, work] {
        current = state.get();
        const Log log = [state](const std::string& line) {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->lines.push_back(line);
        };
        int code = -1;
        try {
            code = work(log);
        } catch (const std::exception& e) {
            log(std::string("ошибка: ") + e.what());
        }
        state->exit_code = code;
        state->running = false;
        current = nullptr;
    });
    return true;
}

bool Job::running() const {
    return state_ && state_->running.load();
}

std::vector<std::string> Job::take_lines() {
    if (!state_) return {};
    std::lock_guard<std::mutex> lock(state_->mutex);
    std::vector<std::string> out;
    out.swap(state_->lines);
    return out;
}

int Job::exit_code() const {
    return state_ ? state_->exit_code.load() : -1;
}

bool Job::cancelled() const {
    return state_ && state_->cancel.load();
}

bool Job::timed_out() const {
    return state_ && state_->timed_out.load();
}

void Job::cancel() {
    if (state_) state_->cancel = true;
}

void Job::wait() {
    if (thread_.joinable()) thread_.join();
}

bool Job::wait_for(int ms) {
    const auto end = clock_type::now() + std::chrono::milliseconds(ms);
    while (running() && clock_type::now() < end) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (running()) return false;
    wait();
    return true;
}

void Job::detach() {
    if (thread_.joinable()) thread_.detach();
}

} // namespace job
