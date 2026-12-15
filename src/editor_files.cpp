#include "editor_files.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <utility>

#include <fcntl.h>
#include <sys/stat.h>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#include <share.h>
#else
#include <sys/file.h>
#include <unistd.h>
#endif

namespace editor_files {
namespace fs = std::filesystem;
namespace {
std::string unique_id() {
    static std::mt19937_64 random(std::random_device{}());
    return std::to_string(random());
}

bool fail(std::string& error, const std::error_code& ec) {
    error = ec.message();
    return false;
}

bool replace(const fs::path& path, const std::string& bytes, const Contents* expected, std::string& error) {
    // Write beside the destination so publication never crosses a filesystem.
    // Exclusive creation also keeps us from truncating another file on collision.
    const auto temp = path.parent_path() / (".glitch-" + unique_id() + ".tmp");
#ifdef _WIN32
    const int fd = _wopen(temp.c_str(), _O_WRONLY | _O_BINARY | _O_CREAT | _O_EXCL | _O_NOINHERIT,
                          _S_IREAD | _S_IWRITE);
#else
    const int fd = ::open(temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
#endif
    if (fd < 0) return fail(error, {errno, std::generic_category()});
    std::error_code ec;
    size_t off = 0;
    while (off < bytes.size()) {
        const auto count = static_cast<unsigned>(std::min<size_t>(bytes.size() - off, 1 << 20));
#ifdef _WIN32
        const int n = _write(fd, bytes.data() + off, count);
#else
        const auto n = ::write(fd, bytes.data() + off, count);
#endif
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            ec = {n < 0 ? errno : EIO, std::generic_category()};
            break;
        }
        off += size_t(n);
    }
#ifdef _WIN32
    if (!ec && _commit(fd)) ec = {errno, std::generic_category()};
    if (_close(fd) && !ec) ec = {errno, std::generic_category()};
#else
    if (!ec && expected && expected->has_value()) {
        struct stat st{};
        if (::stat(path.c_str(), &st) || ::fchmod(fd, st.st_mode & 0777)) ec = {errno, std::generic_category()};
    }
    if (!ec && ::fsync(fd)) ec = {errno, std::generic_category()};
    if (::close(fd) && !ec) ec = {errno, std::generic_category()};
#endif
    auto cleanup = [&] { std::error_code ignored; fs::remove(temp, ignored); };
    if (ec) { cleanup(); return fail(error, ec); }
    // A user confirmation applies only to the version the user was warned about.
    if (expected) {
        Contents current;
        if (!read(path.u8string(), current, error)) { cleanup(); return false; }
        if (current != *expected) {
            cleanup();
            error = "Файл изменился во время записи. Повторите сохранение.";
            return false;
        }
    }
#ifdef _WIN32
    const DWORD flags = MOVEFILE_WRITE_THROUGH | ((!expected || *expected) ? MOVEFILE_REPLACE_EXISTING : 0);
    if (!MoveFileExW(temp.c_str(), path.c_str(), flags)) ec = {int(GetLastError()), std::system_category()};
#else
    if (expected && !*expected) {
        // Do not clobber a file that appeared after the existence check.
        if (::link(temp.c_str(), path.c_str())) ec = {errno, std::generic_category()};
        cleanup();
    } else {
        fs::rename(temp, path, ec);
    }
#endif
    if (ec) { cleanup(); return fail(error, ec); }
    return true;
}
} // namespace

bool read(const std::string& path, Contents& out, std::string& error) {
    const auto file = fs::u8path(path);
    std::error_code ec;
    const auto state = fs::status(file, ec);
    if (state.type() == fs::file_type::not_found) {
        out.reset();
        return true;
    }
    if (ec) return fail(error, ec);
    if (!fs::is_regular_file(state)) { error = "Путь не указывает на обычный файл"; return false; }
    std::ifstream in(file, std::ios::binary);
    if (!in) return fail(error, {errno, std::generic_category()});
    std::string data;
    char block[16384];
    while (in.read(block, sizeof block)) data.append(block, sizeof block);
    data.append(block, size_t(in.gcount()));
    if (in.bad() || !in.eof()) { error = "Не удалось дочитать файл"; return false; }
    out = std::move(data);
    return true;
}

bool same_file(const std::string& a, const std::string& b) {
    if (a.empty() || b.empty()) return false;
    if (a == b) return true;
    std::error_code ec;
    return fs::equivalent(fs::u8path(a), fs::u8path(b), ec) && !ec;
}

bool save(const std::string& path, const std::string& bytes, const Contents& expected, std::string& error) {
    std::error_code ec;
    auto file = fs::u8path(path);
    if (fs::is_symlink(file, ec)) {
        file = fs::canonical(file, ec);
        if (ec) return fail(error, ec);
    }
    if (expected) {
        const auto perms = fs::status(file, ec).permissions();
        if (ec) return fail(error, ec);
        if ((perms & (fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write)) == fs::perms::none) {
            error = "Файл только для чтения";
            return false;
        }
#ifndef _WIN32
        if (::access(file.c_str(), W_OK) != 0) return fail(error, {errno, std::generic_category()});
#endif
    }
    return replace(file, bytes, &expected, error);
}

Draft::Draft(std::string path) : path_(std::move(path)) {
    const auto lock = fs::u8path(path_ + ".lock");
#ifdef _WIN32
    lock_ = _wsopen(lock.c_str(), _O_RDWR | _O_CREAT | _O_NOINHERIT, _SH_DENYRW, _S_IREAD | _S_IWRITE);
#else
    lock_ = ::open(lock.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (lock_ >= 0 && ::flock(lock_, LOCK_EX | LOCK_NB)) {
        ::close(lock_);
        lock_ = -1;
    }
#endif
}

Draft::~Draft() {
    if (lock_ < 0) return;
#ifdef _WIN32
    _close(lock_);
#else
    ::close(lock_);
#endif
    std::error_code ec;
    if (!fs::exists(fs::u8path(path_), ec) && !ec) fs::remove(fs::u8path(path_ + ".lock"), ec);
}

std::unique_ptr<Draft> Draft::create(const std::string& data_dir) {
    if (data_dir.empty()) return {};
    const auto dir = fs::u8path(data_dir) / "recovery";
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) return {};
    const auto file = dir / (unique_id() + ".draft");
    auto draft = std::unique_ptr<Draft>(new Draft(file.u8string()));
    if (draft->lock_ < 0 || fs::exists(file, ec) || ec) return {};
    return draft;
}

std::vector<std::unique_ptr<Draft>> Draft::claim(const std::string& data_dir) {
    std::vector<std::unique_ptr<Draft>> result;
    if (data_dir.empty()) return result;
    std::error_code ec;
    for (fs::directory_iterator it(fs::u8path(data_dir) / "recovery", ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().extension() != ".draft" || it->is_symlink(ec) || !it->is_regular_file(ec)) continue;
        auto draft = std::unique_ptr<Draft>(new Draft(it->path().u8string()));
        if (draft->lock_ >= 0 && fs::exists(it->path(), ec)) result.push_back(std::move(draft));
    }
    return result;
}

bool Draft::write(const std::string& source, const std::string& bytes, std::string& error) {
    return replace(fs::u8path(path_), source + '\0' + bytes, nullptr, error);
}

bool Draft::restore(std::string& source, std::string& bytes) const {
    Contents data;
    std::string error;
    if (!read(path_, data, error) || !data) return false;
    const size_t pos = data->find('\0');
    if (pos == std::string::npos) return false;
    source = data->substr(0, pos);
    bytes = data->substr(pos + 1);
    return true;
}

bool Draft::discard() {
    std::error_code ec;
    fs::remove(fs::u8path(path_), ec);
    return !ec;
}
} // namespace editor_files
