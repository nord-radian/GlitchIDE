#include "download.hpp"

#include "job.hpp"

namespace download {

std::string quote_arg(const std::string& s) {
#ifdef _WIN32
    return "\"" + s + "\"";
#else
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') out += "'\\''";
        else out += c;
    }
    return out + "'";
#endif
}

std::string build_command(const std::string& url, const std::string& dest) {
    return "curl -fsSL --retry 2 -o " + quote_arg(dest) + " " + quote_arg(url) + " 2>&1";
}

int download_file(const std::string& url, const std::string& dest, const job::Log& log) {
    const std::vector<std::string> argv = {"curl", "-fsSL", "--retry", "2", "-o", dest, url};
    const int rc = job::run_argv(argv, log);
    if (rc == -1) {
        log("не удалось запустить curl: проверьте, что curl установлен и доступен в PATH");
    }
    return rc;
}

} // namespace download
