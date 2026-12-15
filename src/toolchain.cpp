#include "toolchain.hpp"

#include <cstdlib>
#include <filesystem>
#include <system_error>
#include <vector>

#include "archive.hpp"
#include "download.hpp"

namespace fs = std::filesystem;

namespace toolchain {

namespace {

std::string quoted(const std::string& s) {
    return "\"" + s + "\"";
}

bool ends_with(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool is_file(const fs::path& p) {
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}

char path_separator() {
#ifdef _WIN32
    return ';';
#else
    return ':';
#endif
}

std::vector<std::string> path_dirs() {
    std::vector<std::string> out;
    const char* path = std::getenv("PATH");
    if (!path) return out;
    const std::string list = path;
    std::size_t start = 0;
    while (start <= list.size()) {
        const std::size_t end = list.find(path_separator(), start);
        const std::string part = list.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (!part.empty()) out.push_back(part);
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return out;
}

// Folder under `root` (at most a few levels deep) that holds the file `name`.
std::string find_dir_of(const fs::path& root, const std::string& name) {
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        if (it.depth() > 5) {
            it.disable_recursion_pending();
            continue;
        }
        std::error_code e2;
        if (it->is_regular_file(e2) && it->path().filename().u8string() == name) {
            return it->path().parent_path().u8string();
        }
    }
    return {};
}

} // namespace

std::string prefix_id(const std::string& prefix) {
    std::string id = prefix;
    while (!id.empty() && id.back() == '-') id.pop_back();
    return id;
}

static bool is_sdcc_prefix(const std::string& prefix) {
    return prefix == "sdcc" || prefix == "sdcc-";
}

std::string tool_name(const std::string& prefix, const std::string& tool) {
#ifdef _WIN32
    if (is_sdcc_prefix(prefix)) return std::string("sdcc.exe");
    return prefix + tool + ".exe";
#else
    if (is_sdcc_prefix(prefix)) return "sdcc";
    return prefix + tool;
#endif
}

std::string tool_command(const std::string& dir, const std::string& prefix, const std::string& tool) {
    const std::string name = tool_name(prefix, tool);
    if (dir.empty()) return name;
    return quoted((fs::u8path(dir) / fs::u8path(name)).u8string());
}

bool available(const std::string& dir, const std::string& prefix) {
    const std::string name = is_sdcc_prefix(prefix) ? tool_name(prefix, "sdcc") : tool_name(prefix, "gcc");
    if (!dir.empty()) return is_file(fs::u8path(dir) / fs::u8path(name));
    for (const std::string& part : path_dirs()) {
        if (is_file(fs::u8path(part) / fs::u8path(name))) return true;
    }
    return false;
}

std::string find_in_path(const std::string& prefix) {
    const std::string name = is_sdcc_prefix(prefix) ? tool_name(prefix, "sdcc") : tool_name(prefix, "gcc");
    for (const std::string& part : path_dirs()) {
        if (is_file(fs::u8path(part) / fs::u8path(name))) return part;
    }
    return {};
}

std::string find_program(const std::string& name) {
    if (name.empty()) return {};
    const fs::path n = fs::u8path(name);
    if (n.has_parent_path()) {
        return is_file(n) ? n.u8string() : std::string{};
    }
    for (const std::string& part : path_dirs()) {
        const fs::path p = fs::u8path(part) / n;
        if (is_file(p)) return p.u8string();
    }
#ifdef _WIN32
    if (!ends_with(name, ".exe")) {
        const std::string exe = name + ".exe";
        for (const std::string& part : path_dirs()) {
            const fs::path p = fs::u8path(part) / fs::u8path(exe);
            if (is_file(p)) return p.u8string();
        }
    }
#endif
    return {};
}

std::string version(const std::string& dir, const std::string& prefix) {
    std::string first;
    const std::string name = tool_name(prefix, "gcc");
    const std::string prog = dir.empty() ? name : (fs::u8path(dir) / fs::u8path(name)).u8string();
    job::run_argv({prog, "--version"}, [&first](const std::string& line) {
        if (first.empty()) first = line;
    });
    return first;
}

int install(const target::Download& d, const std::string& prefix, const std::string& dest,
            const job::Log& log, std::string& bin_dir) {
    std::error_code ec;
    fs::create_directories(fs::u8path(dest), ec);
    const fs::path archive_path = fs::u8path(dest) / fs::u8path("download" + d.extension);
    // The archive is deleted after unpacking: an archive left behind means unpacking did not finish.
    const std::string present = find_dir_of(fs::u8path(dest), tool_name(prefix, "gcc"));
    if (!present.empty() && !is_file(archive_path)) {
        bin_dir = present;
        log("компилятор уже установлен: " + present);
        return 0;
    }
    if (!is_file(archive_path)) {
        const std::string part = archive_path.u8string() + ".part";
        log("загрузка компилятора: " + d.url);
        const int rc = download::download_file(d.url, part, log);
        if (rc != 0) {
            log("curl не загрузил компилятор (код " + std::to_string(rc) + ")");
            return rc != 0 ? rc : 1;
        }
        fs::rename(fs::u8path(part), archive_path, ec);
        if (ec) {
            log("не сохранён архив: " + ec.message());
            return 1;
        }
    }
    log("распаковка компилятора, это займёт несколько минут");
    if (ends_with(d.extension, ".zip")) {
        if (!archive::unpack_zip(archive_path.u8string(), dest, log)) return 1;
    } else {
        std::string tar_flags = "-xf";
        if (ends_with(d.extension, ".tar.xz") || ends_with(d.extension, ".txz")) tar_flags = "-xJf";
        else if (ends_with(d.extension, ".tar.bz2") || ends_with(d.extension, ".tbz2")) tar_flags = "-xjf";
        else if (ends_with(d.extension, ".tar.gz") || ends_with(d.extension, ".tgz")) tar_flags = "-xzf";
        const int rc = job::run_argv({"tar", tar_flags, archive_path.u8string(), "-C", dest}, log);
        if (rc != 0) {
            log("tar не распаковал компилятор (код " + std::to_string(rc) + ")");
            return 1;
        }
    }
    bin_dir = find_dir_of(fs::u8path(dest), tool_name(prefix, "gcc"));
    if (bin_dir.empty()) {
        log("в архиве нет " + tool_name(prefix, "gcc"));
        return 1;
    }
    fs::remove(archive_path, ec);
    log("компилятор установлен: " + bin_dir);
    return 0;
}

} // namespace toolchain
