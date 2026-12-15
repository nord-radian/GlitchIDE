#include "proc.hpp"

#include <chrono>
#include <csignal>
#include <cstring>

#ifdef _WIN32

#include <windows.h>

namespace proc {

namespace {
void close_handle(void*& h) {
    if (h) {
        CloseHandle(static_cast<HANDLE>(h));
        h = nullptr;
    }
}
std::string win_err(const std::string& prefix) {
    const DWORD e = GetLastError();
    char* msg = nullptr;
    FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, e, 0, reinterpret_cast<LPSTR>(&msg), 0, nullptr);
    std::string out = prefix + " (" + std::to_string(e) + ")";
    if (msg) { out += ": "; out += msg; LocalFree(msg); }
    while (!out.empty() && (out.back()=='\n' || out.back()=='\r' || out.back()==' ')) out.pop_back();
    return out;
}
std::string quote_arg(const std::string& a) {
    if (a.empty()) return "\"\"";
    bool need = false;
    for (char c: a) if (c==' '||c=='\t'||c=='"' ) { need=true; break; }
    if (!need) return a;
    std::string out="\"";
    std::size_t bs=0;
    for (char c: a) {
        if (c=='\\') { ++bs; continue; }
        if (c=='"') { out.append(bs*2+1,'\\'); out+='"'; bs=0; continue; }
        if (bs) { out.append(bs,'\\'); bs=0; }
        out+=c;
    }
    if (bs) out.append(bs*2,'\\');
    out+='"';
    return out;
}
} // namespace

bool Child::start(const std::vector<std::string>& argv, const std::string& cwd, bool raw_output) {
    error_.clear();
    raw_output_ = raw_output;
    raw_.clear();
    if (argv.empty()) { error_ = "пустая командная строка"; return false; }
    if (proc_handle_) stop();

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    sa.lpSecurityDescriptor = nullptr;

    HANDLE in_r=nullptr,in_w=nullptr,out_r=nullptr,out_w=nullptr,err_r=nullptr,err_w=nullptr;
    if (!CreatePipe(&out_r, &out_w, &sa, 0)) { error_ = win_err("CreatePipe stdout"); return false; }
    if (!CreatePipe(&err_r, &err_w, &sa, 0)) { CloseHandle(out_r); CloseHandle(out_w); error_ = win_err("CreatePipe stderr"); return false; }
    if (!CreatePipe(&in_r, &in_w, &sa, 0)) { CloseHandle(out_r); CloseHandle(out_w); CloseHandle(err_r); CloseHandle(err_w); error_ = win_err("CreatePipe stdin"); return false; }
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);

    std::string cmd;
    for (size_t i=0;i<argv.size();++i) { if(i) cmd+=' '; cmd += quote_arg(argv[i]); }
    std::vector<char> cmdbuf(cmd.begin(), cmd.end());
    cmdbuf.push_back('\0');

    STARTUPINFOA si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in_r;
    si.hStdOutput = out_w;
    si.hStdError = err_w;
    PROCESS_INFORMATION pi{};
    const char* cwd_ptr = cwd.empty() ? nullptr : cwd.c_str();
    if (!CreateProcessA(nullptr, cmdbuf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, cwd_ptr, &si, &pi)) {
        error_ = win_err("не удалось запустить " + argv[0]);
        CloseHandle(out_r); CloseHandle(out_w); CloseHandle(err_r); CloseHandle(err_w); CloseHandle(in_r); CloseHandle(in_w);
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(out_w); CloseHandle(err_w); CloseHandle(in_r);

    proc_handle_ = pi.hProcess;
    pid_ = pi.dwProcessId;
    reaped_ = false;
    exit_code_ = -1;
    in_handle_ = in_w;
    out_handle_ = out_r;
    err_handle_ = err_r;
    stop_readers_ = false;
    out_thread_ = std::thread([this] { read_pipe(out_handle_, true); });
    err_thread_ = std::thread([this] { read_pipe(err_handle_, false); });
    return true;
}

void Child::read_pipe(void* handle, bool is_stdout) {
    std::string partial;
    char buffer[4096];
    while (!stop_readers_) {
        DWORD avail = 0;
        if (!PeekNamedPipe(static_cast<HANDLE>(handle), nullptr, 0, nullptr, &avail, nullptr)) break;
        if (avail == 0) {
            if (stop_readers_) break;
            DWORD ec = 0;
            if (proc_handle_ && GetExitCodeProcess(static_cast<HANDLE>(proc_handle_), &ec) && ec != STILL_ACTIVE) {
                // drain remaining
            } else {
                Sleep(20);
                continue;
            }
        }
        DWORD n = 0;
        const DWORD want = avail > 0 ? (avail < sizeof(buffer) ? avail : (DWORD)sizeof(buffer)) : (DWORD)sizeof(buffer);
        if (!ReadFile(static_cast<HANDLE>(handle), buffer, want, &n, nullptr) || n == 0) break;
        partial.append(buffer, static_cast<std::size_t>(n));
        if (raw_output_ && is_stdout) {
            std::lock_guard<std::mutex> lock(mutex_);
            raw_ += partial;
            partial.clear();
            continue;
        }
        if (raw_output_) { partial.clear(); continue; }
        std::vector<std::string> done;
        for (auto nl = partial.find('\n'); nl != std::string::npos; nl = partial.find('\n')) {
            std::string line = partial.substr(0, nl);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            done.push_back(std::move(line));
            partial.erase(0, nl + 1);
        }
        if (!done.empty()) {
            std::lock_guard<std::mutex> lock(mutex_);
            for (auto& line : done) lines_.push_back(std::move(line));
        }
    }
    // drain after exit
    for (;;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(static_cast<HANDLE>(handle), nullptr, 0, nullptr, &avail, nullptr) || avail == 0) break;
        DWORD n = 0;
        if (!ReadFile(static_cast<HANDLE>(handle), buffer, (DWORD)sizeof(buffer), &n, nullptr) || n == 0) break;
        partial.append(buffer, n);
    }
    if (!partial.empty()) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (raw_output_ && is_stdout) raw_ += partial;
        else if (!raw_output_) lines_.push_back(partial);
    }
}

void Child::reap(bool block) {
    if (reaped_ || !proc_handle_) return;
    DWORD wait = WaitForSingleObject(static_cast<HANDLE>(proc_handle_), block ? INFINITE : 0);
    if (wait == WAIT_OBJECT_0) {
        DWORD ec = 0;
        GetExitCodeProcess(static_cast<HANDLE>(proc_handle_), &ec);
        exit_code_ = static_cast<int>(ec);
        reaped_ = true;
    }
}

bool Child::running() { reap(false); return proc_handle_ && !reaped_; }
int Child::exit_code() { reap(false); return reaped_ ? exit_code_ : -1; }

bool Child::write_line(const std::string& line) {
    if (!in_handle_ || !running()) return false;
    const std::string data = line + "\n";
    DWORD written = 0;
    const BOOL ok = WriteFile(static_cast<HANDLE>(in_handle_), data.data(), (DWORD)data.size(), &written, nullptr);
    return ok && written == data.size();
}

std::vector<std::string> Child::take_lines() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::string> out;
    out.swap(lines_);
    return out;
}

std::string Child::take_output() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::string out;
    out.swap(raw_);
    return out;
}

void Child::close_stdin() { close_handle(in_handle_); }

void Child::stop(int grace_ms) {
    close_stdin();
    if (proc_handle_ && !reaped_) {
        WaitForSingleObject(static_cast<HANDLE>(proc_handle_), (DWORD)grace_ms);
        reap(false);
        if (!reaped_) {
            TerminateProcess(static_cast<HANDLE>(proc_handle_), 1);
            WaitForSingleObject(static_cast<HANDLE>(proc_handle_), 2000);
            reap(true);
        }
    }
    stop_readers_ = true;
    if (out_thread_.joinable()) out_thread_.join();
    if (err_thread_.joinable()) err_thread_.join();
    close_handle(out_handle_);
    close_handle(err_handle_);
    if (proc_handle_) { CloseHandle(static_cast<HANDLE>(proc_handle_)); proc_handle_ = nullptr; }
    pid_ = 0;
}

} // namespace proc

#else

#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>

namespace proc {

namespace {

void ignore_sigpipe() {
    struct sigaction current {};
    sigaction(SIGPIPE, nullptr, &current);
    if (current.sa_handler == SIG_DFL) {
        struct sigaction ignore {};
        ignore.sa_handler = SIG_IGN;
        sigaction(SIGPIPE, &ignore, nullptr);
    }
}

void close_fd(int& fd) {
    if (fd >= 0) close(fd);
    fd = -1;
}

} // namespace

bool Child::start(const std::vector<std::string>& argv, const std::string& cwd, bool raw_output) {
    error_.clear();
    raw_output_ = raw_output;
    raw_.clear();
    if (argv.empty()) {
        error_ = "пустая командная строка";
        return false;
    }
    if (pid_ > 0) stop();
    ignore_sigpipe();

    int in_pipe[2], out_pipe[2], err_pipe[2], exec_pipe[2];
    if (pipe2(in_pipe, O_CLOEXEC) != 0) {
        error_ = std::string("pipe: ") + std::strerror(errno);
        return false;
    }
    if (pipe2(out_pipe, O_CLOEXEC) != 0) {
        error_ = std::string("pipe: ") + std::strerror(errno);
        close(in_pipe[0]);
        close(in_pipe[1]);
        return false;
    }
    if (pipe2(err_pipe, O_CLOEXEC) != 0 || pipe2(exec_pipe, O_CLOEXEC) != 0) {
        error_ = std::string("pipe: ") + std::strerror(errno);
        for (int fd : {in_pipe[0], in_pipe[1], out_pipe[0], out_pipe[1]}) close(fd);
        return false;
    }

    // Everything the child needs is prepared before fork(): no allocation after it.
    std::vector<char*> args;
    for (const std::string& a : argv) args.push_back(const_cast<char*>(a.c_str()));
    args.push_back(nullptr);

    const pid_t pid = fork();
    if (pid < 0) {
        error_ = std::string("fork: ") + std::strerror(errno);
        for (int fd : {in_pipe[0], in_pipe[1], out_pipe[0], out_pipe[1], err_pipe[0], err_pipe[1],
                       exec_pipe[0], exec_pipe[1]})
            close(fd);
        return false;
    }
    if (pid == 0) {
        setsid();
        dup2(in_pipe[0], 0);
        dup2(out_pipe[1], 1);
        dup2(err_pipe[1], 2);
        if (!cwd.empty() && chdir(cwd.c_str()) != 0) {
            const int e = errno;
            write(exec_pipe[1], &e, sizeof e);
            _exit(127);
        }
        execvp(args[0], args.data());
        const int e = errno;
        write(exec_pipe[1], &e, sizeof e);
        _exit(127);
    }

    close(in_pipe[0]);
    close(out_pipe[1]);
    close(err_pipe[1]);
    close(exec_pipe[1]);
    int child_errno = 0;
    const ssize_t got = read(exec_pipe[0], &child_errno, sizeof child_errno);
    close(exec_pipe[0]);
    if (got == static_cast<ssize_t>(sizeof child_errno)) {
        error_ = "не удалось запустить " + argv[0] + ": " + std::strerror(child_errno);
        int st = 0;
        waitpid(pid, &st, 0);
        close(in_pipe[1]);
        close(out_pipe[0]);
        close(err_pipe[0]);
        return false;
    }

    pid_ = pid;
    reaped_ = false;
    exit_code_ = -1;
    in_fd_ = in_pipe[1];
    out_fd_ = out_pipe[0];
    err_fd_ = err_pipe[0];
    stop_readers_ = false;
    out_thread_ = std::thread([this] { read_pipe(out_fd_); });
    err_thread_ = std::thread([this] { read_pipe(err_fd_); });
    return true;
}

void Child::read_pipe(int fd) {
    std::string partial;
    char buffer[4096];
    while (true) {
        pollfd p{fd, POLLIN, 0};
        const int ready = poll(&p, 1, 100);
        if (ready < 0 && errno == EINTR) continue;
        if (ready == 0) {
            if (stop_readers_) break;
            continue;
        }
        if (ready < 0) break;
        const ssize_t n = read(fd, buffer, sizeof buffer);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        partial.append(buffer, static_cast<std::size_t>(n));
        if (raw_output_ && fd == out_fd_) {
            std::lock_guard<std::mutex> lock(mutex_);
            raw_ += partial;
            partial.clear();
            continue;
        }
        if (raw_output_) {
            partial.clear(); // stderr of a protocol process is not part of the stream
            continue;
        }
        std::vector<std::string> done;
        for (auto nl = partial.find('\n'); nl != std::string::npos; nl = partial.find('\n')) {
            std::string line = partial.substr(0, nl);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            done.push_back(std::move(line));
            partial.erase(0, nl + 1);
        }
        if (!done.empty()) {
            std::lock_guard<std::mutex> lock(mutex_);
            for (auto& line : done) lines_.push_back(std::move(line));
        }
    }
    if (!partial.empty()) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (raw_output_) raw_ += partial;
        else lines_.push_back(partial);
    }
}

void Child::reap(bool block) {
    if (reaped_ || pid_ <= 0) return;
    int st = 0;
    const pid_t r = waitpid(static_cast<pid_t>(pid_), &st, block ? 0 : WNOHANG);
    if (r == static_cast<pid_t>(pid_)) {
        reaped_ = true;
        exit_code_ = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    } else if (r < 0 && errno == ECHILD) {
        reaped_ = true;
    }
}

bool Child::running() {
    reap(false);
    return pid_ > 0 && !reaped_;
}

int Child::exit_code() {
    reap(false);
    return reaped_ ? exit_code_ : -1;
}

bool Child::write_line(const std::string& line) {
    if (in_fd_ < 0 || !running()) return false;
    const std::string data = line + "\n";
    std::size_t done = 0;
    while (done < data.size()) {
        const ssize_t n = write(in_fd_, data.data() + done, data.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        done += static_cast<std::size_t>(n);
    }
    return true;
}

std::vector<std::string> Child::take_lines() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::string> out;
    out.swap(lines_);
    return out;
}

std::string Child::take_output() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::string out;
    out.swap(raw_);
    return out;
}

void Child::close_stdin() {
    close_fd(in_fd_);
}

void Child::stop(int grace_ms) {
    close_stdin();
    if (pid_ > 0) {
        if (!reaped_) {
            kill(-static_cast<pid_t>(pid_), SIGTERM);
            for (int waited = 0; waited < grace_ms && !reaped_; waited += 20) {
                reap(false);
                if (!reaped_) std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            if (!reaped_) {
                kill(-static_cast<pid_t>(pid_), SIGKILL);
                reap(true);
            }
        }
        // Members of the group that outlived the leader still hold the pipes.
        kill(-static_cast<pid_t>(pid_), SIGKILL);
    }
    stop_readers_ = true;
    if (out_thread_.joinable()) out_thread_.join();
    if (err_thread_.joinable()) err_thread_.join();
    close_fd(out_fd_);
    close_fd(err_fd_);
    pid_ = -1;
}

} // namespace proc

#endif
