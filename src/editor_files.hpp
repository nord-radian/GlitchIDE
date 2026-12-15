#pragma once

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace editor_files {

// A missing file differs from an empty one. I/O errors never count as missing.
using Contents = std::optional<std::string>;
bool read(const std::string& path, Contents& out, std::string& error);
bool same_file(const std::string& a, const std::string& b);
bool save(const std::string& path, const std::string& bytes, const Contents& expected, std::string& error);

// A separate lock survives atomic replacement of the journal. Closing the
// handle leaves the draft recoverable, while discard() removes it explicitly.
class Draft {
public:
    ~Draft();
    Draft(const Draft&) = delete;
    Draft& operator=(const Draft&) = delete;
    static std::unique_ptr<Draft> create(const std::string& data_dir);
    static std::vector<std::unique_ptr<Draft>> claim(const std::string& data_dir);
    bool write(const std::string& source, const std::string& bytes, std::string& error);
    bool restore(std::string& source, std::string& bytes) const;
    bool discard();

private:
    explicit Draft(std::string path);
    std::string path_;
    int lock_ = -1;
};

} // namespace editor_files
