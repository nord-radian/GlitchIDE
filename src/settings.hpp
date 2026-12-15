#pragma once

#include <map>
#include <string>
#include <utility>

namespace ide {

// Key=value settings kept in the user data directory.
class Settings {
public:
    void set_path(std::string path) { path_ = std::move(path); }
    bool load();
    bool save() const;
    std::string get(const std::string& key, const std::string& fallback = {}) const;
    void set(const std::string& key, const std::string& value) { values_[key] = value; }

private:
    std::string path_;
    std::map<std::string, std::string> values_;
};

} // namespace ide
