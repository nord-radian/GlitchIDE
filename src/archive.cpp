#include "archive.hpp"

#include <cstring>
#include <filesystem>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
extern "C" {
#include "miniz.h"
}
#pragma GCC diagnostic pop

namespace fs = std::filesystem;

namespace archive {

namespace {

bool safe_name(const std::string& name) {
    if (name.empty() || name[0] == '/' || name[0] == '\\') return false;
    if (name.find(':') != std::string::npos) return false;
    std::size_t start = 0;
    while (start <= name.size()) {
        const std::size_t end = name.find_first_of("/\\", start);
        const std::string part = name.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (part == "..") return false;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return true;
}

} // namespace

bool unpack_zip(const std::string& archive, const std::string& dest, const job::Log& log) {
    mz_zip_archive zip;
    std::memset(&zip, 0, sizeof zip);
    if (!mz_zip_reader_init_file(&zip, archive.c_str(), 0)) {
        log("не открыт архив: " + archive);
        return false;
    }
    const mz_uint count = mz_zip_reader_get_num_files(&zip);
    bool ok = true;
    for (mz_uint i = 0; i < count && ok; ++i) {
        mz_zip_archive_file_stat stat;
        if (!mz_zip_reader_file_stat(&zip, i, &stat)) {
            ok = false;
            break;
        }
        const std::string name = stat.m_filename;
        if (!safe_name(name)) continue;
        const fs::path target = fs::u8path(dest) / fs::u8path(name);
        std::error_code ec;
        if (mz_zip_reader_is_file_a_directory(&zip, i)) {
            fs::create_directories(target, ec);
            continue;
        }
        fs::create_directories(target.parent_path(), ec);
        if (!mz_zip_reader_extract_to_file(&zip, i, target.string().c_str(), 0)) {
            log("не распаковано: " + name);
            ok = false;
        }
    }
    mz_zip_reader_end(&zip);
    return ok;
}

} // namespace archive
