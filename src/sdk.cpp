#include "sdk.hpp"

#include <filesystem>
#include <fstream>
#include <system_error>

#include "archive.hpp"
#include "download.hpp"
#include "esp_image.hpp"

namespace fs = std::filesystem;

namespace sdk {

namespace {

std::string hex(const std::vector<std::uint8_t>& bytes) {
    std::string out;
    char buf[3];
    for (std::uint8_t b : bytes) {
        std::snprintf(buf, sizeof buf, "%02x", b);
        out += buf;
    }
    return out;
}

bool is_dir(const fs::path& p) {
    std::error_code ec;
    return fs::is_directory(p, ec);
}

bool is_file(const fs::path& p) {
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}

} // namespace

int fetch(const target::Target& t, const std::string& cache_dir, const job::Log& log, std::string& root) {
    const fs::path base = fs::u8path(cache_dir) / fs::u8path(t.name);
    fs::create_directories(base);

    if (t.sdk.kind == "zip") {
        const fs::path unpacked = base / "unpacked";
        const fs::path top = unpacked / fs::u8path(t.sdk.root);
        const fs::path archive = base / "download.zip";
        if (!t.sdk.sha256.empty() && is_file(archive) && !is_dir(top)) {
            std::vector<std::uint8_t> digest;
            std::string error;
            if (!esp::file_sha256(archive.u8string(), digest, error) || hex(digest) != t.sdk.sha256) {
                log("контрольная сумма SDK не совпала, архив удалён, загрузим заново");
                std::error_code ec;
                fs::remove(archive, ec);
            }
        }
        if (!is_dir(top)) {
            if (!is_file(archive)) {
                log("загрузка " + t.sdk.url);
                const std::string part = archive.u8string() + ".part";
                const int rc = download::download_file(t.sdk.url, part, log);
                if (rc != 0) {
                    log("curl не загрузил архив (код " + std::to_string(rc) + ")");
                    return rc != 0 ? rc : 1;
                }
                std::error_code ec;
                fs::rename(fs::u8path(part), archive, ec);
                if (ec) {
                    log("не сохранён архив: " + ec.message());
                    return 1;
                }
            }
            log("распаковка SDK");
            std::error_code ec;
            fs::remove_all(unpacked, ec);
            if (!archive::unpack_zip(archive.u8string(), unpacked.u8string(), log)) return 1;
        }
        if (!t.sdk.sha256.empty() && is_file(archive)) {
            std::vector<std::uint8_t> digest;
            std::string error;
            if (!esp::file_sha256(archive.u8string(), digest, error) || hex(digest) != t.sdk.sha256) {
                log("контрольная сумма SDK не совпала");
                return 1;
            }
        }
        root = top.u8string();
    } else if (t.sdk.kind == "git") {
        const fs::path repo = base / "repo";
        const fs::path marker = base / "commit.txt";
        bool ready = is_dir(repo / ".git");
        if (ready && !t.sdk.commit.empty()) {
            std::ifstream in(marker);
            std::string recorded;
            std::getline(in, recorded);
            ready = recorded == t.sdk.commit;
        }
        if (!ready) {
            log("git clone " + t.sdk.url + (t.sdk.rev.empty() ? std::string() : " (" + t.sdk.rev + ")"));
            std::error_code ec;
            fs::remove_all(repo, ec);
            fs::remove(marker, ec);
            if (!t.sdk.commit.empty()) {
                // Fetch only the pinned commit: the archive of the whole history is not needed.
                if (job::run_argv({"git", "clone", "--filter=blob:none", "--no-checkout", t.sdk.url, repo.u8string()}, log) != 0) {
                    log("git clone завершился с ошибкой");
                    return 1;
                }
                if (job::run_argv({"git", "-C", repo.u8string(), "fetch", "--depth", "1", "origin", t.sdk.commit}, log) != 0) {
                    log("git не получил коммит " + t.sdk.commit);
                    return 1;
                }
                if (job::run_argv({"git", "-C", repo.u8string(), "checkout", "--detach", "FETCH_HEAD"}, log) != 0) {
                    log("git не переключился на коммит " + t.sdk.commit);
                    return 1;
                }
            } else {
                std::vector<std::string> cmd = {"git", "-c", "advice.detachedHead=false", "clone", "--depth", "1"};
                if (!t.sdk.rev.empty()) { cmd.push_back("--branch"); cmd.push_back(t.sdk.rev); }
                cmd.push_back(t.sdk.url);
                cmd.push_back(repo.u8string());
                const int rc = job::run_argv(cmd, log);
                if (rc != 0) {
                    log("git clone завершился с кодом " + std::to_string(rc));
                    return rc != 0 ? rc : 1;
                }
            }
            if (!t.sdk.commit.empty()) {
                std::ofstream out(marker, std::ios::binary | std::ios::trunc);
                out << t.sdk.commit << "\n";
            }
        }
        // Submodules are checked on every run: a cached clone may still lack them.
        for (const std::string& path : t.sdk.submodules) {
            std::error_code ec;
            const fs::path sub_dir = repo / fs::u8path(path);
            if (is_dir(sub_dir) && !fs::is_empty(sub_dir, ec)) continue;
            log("подмодуль " + path);
            const int rc = job::run_argv({"git", "-C", repo.u8string(), "submodule", "update", "--init", "--depth", "1", "--", path}, log);
            if (rc != 0) {
                log("не загружен подмодуль " + path);
                return 1;
            }
        }
        root = (repo / fs::u8path(t.sdk.root)).u8string();
    } else {
        log("неизвестный тип SDK: " + t.sdk.kind);
        return 1;
    }

    if (!is_dir(fs::u8path(root))) {
        log("в SDK нет папки " + t.sdk.root);
        return 1;
    }
    return 0;
}

} // namespace sdk
