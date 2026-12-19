#include "download.hpp"

#include "job.hpp"

#include <chrono>
#include <thread>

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

static int fetch(const std::string& url, const std::string& dest, const job::Log& log) {
    const std::vector<std::string> argv = {"curl", "-fsSL", "--retry", "2", "-o", dest, url};
    int rc = job::run_argv(argv, log);
    // curl exit 5 and 6 mean proxy or host resolution failed.
    for (int delay : {1, 2}) {
        if (rc != 5 && rc != 6) break;
        log("Ошибка DNS. Повтор загрузки через " + std::to_string(delay) + " с.");
        for (int i = 0; i < delay * 10; ++i) {
            if (job::stop_requested()) return -1;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (job::stop_requested()) return -1;
        rc = job::run_argv(argv, log);
    }
    if (rc == 5 || rc == 6) log("Не удалось определить адрес сервера или прокси. Проверьте DNS и сеть.");
    if (rc == -1) {
        log("не удалось запустить curl: проверьте, что curl установлен и доступен в PATH");
    }
    return rc;
}

int download_file(const std::string& url, const std::string& dest, const job::Log& log) {
    const int rc = fetch(url, dest, log);
    const std::string arm = "https://developer.arm.com/-/media/Files/downloads/gnu/15.2.rel1/binrel/";
    if (url.rfind(arm, 0) != 0 || job::stop_requested()) return rc;
    // Retry transport and HTTP errors, never local write errors or cancellation.
    if (rc != 6 && rc != 7 && rc != 18 && rc != 22 && rc != 28 && rc != 35 && rc != 56)
        return rc;
    const auto file = url.substr(arm.size());
    if (file != "arm-gnu-toolchain-15.2.rel1-mingw-w64-x86_64-arm-none-eabi.zip" &&
        file != "arm-gnu-toolchain-15.2.rel1-x86_64-arm-none-eabi.tar.xz") return rc;
    const auto direct = "https://armkeil.blob.core.windows.net/developer/files/downloads/gnu/15.2.rel1/binrel/" + file;
    log("Основная ссылка ARM недоступна. Прямая загрузка из Arm Keil: " + direct);
    return fetch(direct, dest, log);
}

} // namespace download
