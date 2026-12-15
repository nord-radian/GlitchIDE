#include "idf_units.hpp"

#include <algorithm>
#include <filesystem>
#include <set>
#include <sstream>

namespace fs = std::filesystem;

namespace idf {

namespace {

std::string absolute(const std::string& dir, const std::string& p) {
    const fs::path path = fs::u8path(p);
    if (path.is_absolute()) return path.lexically_normal().u8string();
    return (fs::u8path(dir) / path).lexically_normal().u8string();
}

std::vector<std::string> words(const std::string& text) {
    std::vector<std::string> out;
    std::stringstream ss(text);
    std::string w;
    while (ss >> w) out.push_back(w);
    return out;
}

enum class Language { C, Cxx, Assembly };

Language language_of(const std::string& src) {
    const std::string ext = fs::u8path(src).extension().u8string();
    if (ext == ".S" || ext == ".s") return Language::Assembly;
    if (ext == ".cpp" || ext == ".cc" || ext == ".cxx" || ext == ".C") return Language::Cxx;
    return Language::C;
}

class Units {
public:
    Units(const std::vector<cmake::Component>& build, const std::vector<std::string>& common, const BaseFlags& base)
        : build_(build), common_(common), base_(base) {}

    bool run(std::vector<Unit>& out, std::string& error, bool skip_main) {
        for (const cmake::Component& c : build_) {
            // The project's own main component is compiled by the project, not as a component.
            if (skip_main && c.name == "main") continue;
            if (!add_component(c, out, error)) return false;
        }
        return true;
    }

private:
    const std::vector<cmake::Component>& build_;
    const std::vector<std::string>& common_;
    const BaseFlags& base_;
    std::map<std::string, std::set<std::string>> interface_memo_;

    const cmake::Component* find(const std::string& name) const {
        for (const cmake::Component& c : build_) {
            if (c.name == name) return &c;
        }
        return nullptr;
    }

    // Include directories a component publishes to its users.
    std::vector<std::string> public_includes(const cmake::Component& c) const {
        std::vector<std::string> out;
        for (const std::string& d : c.include_dirs) out.push_back(d);
        for (const std::string& d : c.public_includes) out.push_back(d);
        return out;
    }

    // ESP-IDF's common requirements apply to every component as public requirements.
    std::vector<std::string> public_requirements(const cmake::Component& c) const {
        std::vector<std::string> out = c.requires_public;
        out.insert(out.end(), common_.begin(), common_.end());
        // Optional requirements are linked only when the component is in the build.
        for (const std::string& o : c.optional_public) {
            if (find(o)) out.push_back(o);
        }
        return out;
    }

    std::vector<std::string> private_requirements(const cmake::Component& c) const {
        std::vector<std::string> out = c.requires_private;
        for (const std::string& o : c.optional_private) {
            if (find(o)) out.push_back(o);
        }
        return out;
    }

    // Usage requirements of a component: its public includes and those of its public requirements.
    const std::set<std::string>& interface_of(const cmake::Component& c) {
        const auto memo = interface_memo_.find(c.name);
        if (memo != interface_memo_.end()) return memo->second;
        std::set<std::string> out;
        for (const std::string& d : public_includes(c)) out.insert(d);
        interface_memo_[c.name] = out;  // breaks cycles
        for (const std::string& r : public_requirements(c)) {
            const cmake::Component* dep = find(r);
            if (!dep || dep->name == c.name) continue;
            const std::set<std::string> sub = interface_of(*dep);
            out.insert(sub.begin(), sub.end());
        }
        interface_memo_[c.name] = out;
        return interface_memo_[c.name];
    }

    // Options from the source properties that name this source file.
    static void file_options(const cmake::Component& c, const std::string& src, const std::string& name,
                             std::vector<std::string>& out) {
        for (const cmake::Component::SourceProperty& sp : c.source_properties) {
            if (sp.name != name) continue;
            for (const std::string& f : sp.files) {
                if (absolute(c.dir, f) == src) {
                    for (const std::string& w : words(sp.value)) out.push_back(w);
                }
            }
        }
    }

    // Generator expressions that the ESP-IDF component files use: $<$<TARGET_EXISTS:name>:value>
    // gives value when the component is in the build. Other text is taken as it is.
    std::string evaluate_option(const std::string& raw) const {
        const std::string head = "$<$<TARGET_EXISTS:";
        if (raw.rfind(head, 0) != 0) return raw;
        const std::size_t name_end = raw.find('>', head.size());
        if (name_end == std::string::npos || raw.compare(name_end, 2, ">:") != 0 || raw.back() != '>') return raw;
        std::string name = raw.substr(head.size(), name_end - head.size());
        if (name.rfind("idf::", 0) == 0) name = name.substr(5);
        if (!find(name)) return "";
        return raw.substr(name_end + 2, raw.size() - name_end - 3);
    }

    // COMPILE_DEFINITIONS of a file: items separated by ';', spaces around them dropped.
    static std::vector<std::string> file_definitions(const cmake::Component& c, const std::string& src) {
        std::vector<std::string> values;
        for (const cmake::Component::SourceProperty& sp : c.source_properties) {
            if (sp.name != "COMPILE_DEFINITIONS") continue;
            for (const std::string& f : sp.files) {
                if (absolute(c.dir, f) == src) values.push_back(sp.value);
            }
        }
        std::vector<std::string> out;
        for (const std::string& v : values) {
            std::string item;
            for (char ch : v + ";") {
                if (ch != ';') {
                    item += ch;
                    continue;
                }
                const auto b = item.find_first_not_of(" \t");
                const auto e = item.find_last_not_of(" \t");
                if (b != std::string::npos) out.push_back(item.substr(b, e - b + 1));
                item.clear();
            }
        }
        return out;
    }

    bool add_component(const cmake::Component& c, std::vector<Unit>& out, std::string& error) {
        std::vector<std::string> sources = c.srcs;
        sources.insert(sources.end(), c.target_sources.begin(), c.target_sources.end());
        std::set<std::string> excluded;
        for (const std::string& e : c.exclude_srcs) excluded.insert(absolute(c.dir, e));

        // The include directories of the component: its own, then those of everything it links to.
        std::vector<std::string> includes = base_.includes;
        std::set<std::string> seen_inc;
        auto add_include = [&](const std::string& dir) {
            if (seen_inc.insert(dir).second) includes.push_back("-I" + dir);
        };
        for (const std::string& d : c.private_includes) add_include(d);
        for (const std::string& d : c.priv_include_dirs) add_include(d);
        for (const std::string& d : public_includes(c)) add_include(d);
        std::vector<std::string> links = public_requirements(c);
        const std::vector<std::string> private_links = private_requirements(c);
        links.insert(links.end(), private_links.begin(), private_links.end());
        for (const std::string& r : links) {
            const cmake::Component* dep = find(r);
            if (!dep || dep->name == c.name) continue;
            for (const std::string& d : interface_of(*dep)) add_include(d);
        }

        std::vector<std::string> defines = base_.defines;
        for (const std::string& d : c.definitions) defines.push_back("-D" + d);
        std::vector<std::string> flags;
        for (const std::string& raw : c.compile_options) {
            const std::string o = evaluate_option(raw);
            if (o.empty()) continue;
            if (o.rfind("-D", 0) == 0) defines.push_back(o);
            else flags.push_back(o);
        }

        for (const std::string& s : sources) {
            const std::string src = absolute(c.dir, s);
            if (excluded.count(src)) continue;
            std::error_code ec;
            if (!fs::is_regular_file(fs::u8path(src), ec)) {
                error = "в компоненте " + c.name + " нет исходного файла " + src;
                return false;
            }
            Unit u;
            u.component = c.name;
            u.src = src;
            const fs::path rel = fs::relative(fs::u8path(src), fs::u8path(c.dir), ec);
            u.obj = "obj/" + c.name + "/" + (ec || rel.empty() ? fs::u8path(src).filename().u8string() : rel.u8string()) + ".o";
            const Language lang = language_of(src);
            u.includes = includes;
            u.defines = defines;
            if (lang == Language::Assembly) {
                u.flags = base_.assembly;
            } else {
                u.flags = lang == Language::Cxx ? base_.cxx : base_.c;
                u.flags.insert(u.flags.end(), flags.begin(), flags.end());
            }
            for (const std::string& d : file_definitions(c, src)) u.defines.push_back("-D" + d);
            file_options(c, src, "COMPILE_FLAGS", u.flags);
            out.push_back(std::move(u));
        }
        return true;
    }
};

} // namespace

bool make_units(const std::vector<cmake::Component>& build, const std::vector<std::string>& common,
                const BaseFlags& base, std::vector<Unit>& out, std::string& error, bool skip_main) {
    out.clear();
    Units units(build, common, base);
    return units.run(out, error, skip_main);
}

} // namespace idf
