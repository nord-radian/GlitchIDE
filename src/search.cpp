#include "search.hpp"

#include "project.hpp"
#include "text_search.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace search {

namespace {

bool looks_binary(const std::string& data) {
    // NUL byte or lots of control chars in the prefix => binary.
    const std::size_t n = std::min<std::size_t>(data.size(), 4096);
    std::size_t weird = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const unsigned char c = static_cast<unsigned char>(data[i]);
        if (c == 0) return true;
        if (c < 0x20 && c != '\n' && c != '\r' && c != '\t' && c != '\f') ++weird;
    }
    return n > 0 && weird * 100 / n > 10;
}

bool read_file(const fs::path& path, std::size_t max_bytes, std::string& out) {
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    if (ec) return false;
    if (size > max_bytes) return false;
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    out.assign(static_cast<std::size_t>(size), '\0');
    if (size > 0) in.read(&out[0], static_cast<std::streamsize>(size));
    out.resize(static_cast<std::size_t>(in.gcount()));
    return !looks_binary(out);
}

void search_text(const std::string& rel, const std::string& text, const std::string& needle,
                 const Options& options, Result& out) {
    const bool ci = !options.case_sensitive;
    const std::string needle_cmp = ci ? fold(needle) : needle;
    if (needle_cmp.empty()) return;

    int line_no = 1;
    std::size_t line_start = 0;
    for (std::size_t i = 0; i <= text.size(); ++i) {
        if (i == text.size() || text[i] == '\n') {
            std::size_t line_end = i;
            if (line_end > line_start && text[line_end - 1] == '\r') --line_end;
            const std::string line = text.substr(line_start, line_end - line_start);
            const std::string hay = ci ? fold(line) : line;

            std::size_t pos = 0;
            while ((pos = locate(hay, needle_cmp, pos, options.whole_word)) != std::string::npos) {
                Match m;
                m.file = rel;
                m.line = line_no;
                m.column = static_cast<int>(pos) + 1;
                // Bound display memory on long generated lines with many matches.
                const size_t from = pos > 100 ? pos - 100 : 0;
                size_t left = from, right = std::min(line.size(), from + 320);
                while (left && (line[left] & 0xc0) == 0x80) --left;
                while (right < line.size() && (line[right] & 0xc0) == 0x80) ++right;
                m.text = (left ? "…" : "") + line.substr(left, right - left) + (right < line.size() ? "…" : "");
                out.matches.push_back(std::move(m));
                if (out.matches.size() >= options.max_results) {
                    out.truncated = true;
                    return;
                }
                pos += needle_cmp.size();
            }

            line_start = i + 1;
            ++line_no;
            if (out.truncated) return;
        }
    }
}

} // namespace

Result search_project(const std::string& project_dir, const std::string& query, const Options& options) {
    Result out;
    if (query.empty() || project_dir.empty()) return out;

    size_t snapshot_bytes = 0;
    const std::vector<project::Entry> entries = project::scan(project_dir);
    for (const project::Entry& e : entries) {
        if (e.dir) continue;
        const fs::path path = fs::u8path(project_dir) / fs::u8path(e.rel);
        std::string text;
        const auto tab = options.buffers.find(e.rel);
        if (tab != options.buffers.end()) text = tab->second;
        else if (!read_file(path, options.max_file_bytes, text)) continue;
        if (text.compare(0, 3, "\xef\xbb\xbf") == 0) text.erase(0,3);
        ++out.files_scanned;
        const auto before = out.matches.size();
        search_text(e.rel, text, query, options, out);
        if (options.preview && out.matches.size() > before) {
            snapshot_bytes += text.size();
            if (snapshot_bytes > 16 * 1024 * 1024 || out.originals.size() >= 64) {
                out.truncated = true;
                break;
            }
            out.originals.emplace(e.rel, std::move(text));
        }
        if (out.truncated) break;
    }
    return out;
}

} // namespace search
