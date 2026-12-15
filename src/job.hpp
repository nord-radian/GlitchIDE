#pragma once

#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace job {

using Log = std::function<void(const std::string&)>;
using Work = std::function<int(const Log&)>;

struct JobState;

// Runs a shell command; every output line (stdout and stderr) goes to `log`.
// Inside a Job the command is stopped when the job is cancelled or times out.
// Returns -1 when the command could not start or was stopped.
int run_command(const std::string& command, const Log& log);

// Runs a program without a shell; argv[0] is the executable.
// Every output line (stdout and stderr) goes to `log`. In a Job the process
// is stopped when the job is cancelled or times out. `cwd`, when not empty,
// is the working directory of the child process.
// Returns -1 when the program could not start or was stopped.
int run_argv(const std::vector<std::string>& argv, const Log& log, const std::string& cwd = {});

// True when the current job was cancelled or passed its timeout. Long loops
// that do not start commands call it to stop early. Always false outside a Job.
bool stop_requested();

// Work done in a background thread, so the window keeps redrawing.
class Job {
public:
    ~Job() { wait(); }

    // timeout_s: 0 for no limit. A timed out job stops its running command.
    bool start(Work work, int timeout_s = 0);
    bool running() const;
    std::vector<std::string> take_lines();
    int exit_code() const;
    bool cancelled() const;
    bool timed_out() const;
    void cancel();
    void wait();
    // Waits up to ms for the work to end. False when it is still running.
    bool wait_for(int ms);
    // Stops waiting for the work for good; the thread finishes on its own.
    void detach();

private:
    std::thread thread_;
    std::shared_ptr<JobState> state_;
};

} // namespace job
