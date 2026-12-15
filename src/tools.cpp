#include "tools.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <system_error>

#include <fstream>
#include <sstream>

#include "archive.hpp"
#include "download.hpp"
#include "esp_image.hpp"
#include "json.hpp"

namespace fs = std::filesystem;

namespace tools {

namespace {

std::string g_root;
std::vector<Tool> g_manifest;

bool ends_with(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string hex(const std::vector<std::uint8_t>& bytes) {
    std::string out;
    char buf[3];
    for (std::uint8_t b : bytes) {
        std::snprintf(buf, sizeof buf, "%02x", b);
        out += buf;
    }
    return out;
}

} // namespace

const std::vector<Tool>& manifest() {
    return g_manifest;
}

void set_manifest(std::vector<Tool> tools) {
    g_manifest = std::move(tools);
}

bool load_manifest(const std::string& path, std::string& error) {
    std::ifstream in(fs::u8path(path), std::ios::binary);
    if (!in) {
        error = "нет манифеста инструментов: " + path;
        return false;
    }
    std::stringstream text;
    text << in.rdbuf();
    json::Value root;
    if (!json::parse(text.str(), root, error)) {
        error = path + ": " + error;
        return false;
    }
    const json::Value* list = root.find("tools");
    if (!list || list->type != json::Value::Type::Array) {
        error = path + ": нет списка tools";
        return false;
    }
    std::vector<Tool> tools;
    for (const json::Value& item : list->items) {
        Tool t;
        t.name = item.text("name");
        t.version = item.text("version");
        t.platform = item.text("platform");
        t.url = item.text("url");
        t.sha256 = item.text("sha256");
        t.archive = item.text("archive");
        t.entry = item.text("entry");
        if (t.name.empty() || t.url.empty() || t.sha256.size() != 64 || t.entry.empty()) {
            error = path + ": неполная запись " + t.name;
            return false;
        }
        tools.push_back(t);
    }
    g_manifest = std::move(tools);
    return true;
}

std::string host_platform() {
#ifdef _WIN32
    return "win-x64";
#else
    return "linux-x64";
#endif
}

void set_root(const std::string& dir) {
    g_root = dir;
}

const std::string& root() {
    return g_root;
}

std::string install_dir(const Tool& t) {
    return (fs::u8path(g_root) / fs::u8path(t.name) / fs::u8path(t.version) / fs::u8path(t.platform)).u8string();
}

std::string entry_path(const Tool& t) {
    return (fs::u8path(install_dir(t)) / fs::u8path(t.entry)).u8string();
}

bool installed(const Tool& t) {
    std::error_code ec;
    return !g_root.empty() && fs::is_regular_file(fs::u8path(entry_path(t)), ec);
}

std::string find(const std::string& name) {
    for (const Tool& t : manifest()) {
        if (t.name == name && t.platform == host_platform() && installed(t)) return entry_path(t);
    }
    return {};
}

int install(const Tool& t, const job::Log& log) {
    if (installed(t)) {
        log(t.name + " " + t.version + " уже установлен");
        return 0;
    }
    if (g_root.empty()) {
        log("не задана папка инструментов");
        return 1;
    }
    const std::string dir = install_dir(t);
    std::error_code ec;
    fs::create_directories(fs::u8path(dir), ec);
    if (ec) {
        log("не создана папка " + dir + ": " + ec.message());
        return 1;
    }

    const fs::path archive = fs::u8path(dir) / fs::u8path("download." + t.archive);
    if (!fs::is_regular_file(archive, ec)) {
        const std::string part = archive.u8string() + ".part";
        log("загрузка " + t.name + " " + t.version + ": " + t.url);
        const int rc = download::download_file(t.url, part, log);
        if (rc != 0) {
            log("не загружен " + t.name + " (curl, код " + std::to_string(rc) + ")");
            fs::remove(fs::u8path(part), ec);
            return 1;
        }
        fs::rename(fs::u8path(part), archive, ec);
        if (ec) {
            log("не сохранён архив " + t.name + ": " + ec.message());
            return 1;
        }
    }

    std::vector<std::uint8_t> digest;
    std::string error;
    if (!esp::file_sha256(archive.u8string(), digest, error) || hex(digest) != t.sha256) {
        log("контрольная сумма " + t.name + " не совпала, архив удалён");
        fs::remove(archive, ec);
        return 1;
    }

    log("распаковка " + t.name + " " + t.version);
    if (t.archive == "zip") {
        if (!archive::unpack_zip(archive.u8string(), dir, log)) {
            fs::remove(archive, ec);
            return 1;
        }
    } else {
        std::string flags = "-xzf";
        if (ends_with(t.archive, "xz")) flags = "-xJf";
        else if (ends_with(t.archive, "bz2")) flags = "-xjf";
        const int rc = job::run_argv({"tar", flags, archive.u8string(), "-C", dir}, log);
        if (rc != 0) {
            log("tar не распаковал " + t.name + " (код " + std::to_string(rc) + ")");
            return 1;
        }
    }
    fs::remove(archive, ec);
    if (!installed(t)) {
        log("в архиве нет " + t.entry);
        return 1;
    }
    log("установлено: " + entry_path(t));
    return 0;
}

} // namespace tools
