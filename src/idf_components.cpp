#include "idf_components.hpp"

#include <algorithm>
#include <functional>
#include <filesystem>
#include <set>

namespace fs = std::filesystem;

namespace idf {

namespace {

// Components are looked up by the name of their folder under components/.
class Resolver {
public:
    explicit Resolver(const Project& p) : project_(p) {
        session_.idf_root = p.idf_root;
        session_.globals = p.config;
        session_.globals["IDF_TARGET"] = p.target;
        session_.globals["IDF_TARGET_ARCH"] = p.arch;
        session_.globals["BOOTLOADER_BUILD"] = p.bootloader ? "ON" : "OFF";
        session_.globals["NON_OS_BUILD"] = p.bootloader ? "1" : "0";
        session_.globals["PARTITION_CSV_PATH"] = p.idf_root + "/components/partition_table/partitions_singleapp.csv";
        session_.props["build:IDF_TARGET"] = p.target;
        session_.props["build:IDF_TARGET_ARCH"] = p.arch;
        session_.props["build:IDF_PATH"] = p.idf_root;
        session_.props["build:NON_OS_BUILD"] = p.bootloader ? "1" : "0";
        std::string common;
        for (const std::string& r : p.requires_common) common += (common.empty() ? "" : ";") + r;
        session_.props["build:__COMPONENT_REQUIRES_COMMON"] = common;
        // Values the project provides to the component files; the project name is a token that the
        // build replaces (see espbuild).
        session_.globals["PROJECT_NAME"] = "@APP_NAME@";
        session_.globals["PROJECT_NAME_CUT"] = "@APP_NAME@";
        session_.globals["PROJECT_VER"] = "1";
        session_.globals["PROJECT_VER_CUT"] = "1";
        session_.props["build:IDF_VER"] = p.idf_version;
        session_.globals["CMAKE_C_COMPILER_ID"] = "GNU";
        session_.globals["CMAKE_CXX_COMPILER_ID"] = "GNU";
    }

    bool run(std::vector<cmake::Component>& build, std::string& error) {
        cmake::Component main;
        const std::string main_dir = p_main();
        std::error_code ec;
        if (!fs::is_regular_file(fs::u8path(main_dir) / "CMakeLists.txt", ec)) {
            // No CMakeLists: treat as a simple component (our project layout or plain sources).
            main.name = fs::u8path(main_dir).filename().u8string();
            if (main.name.empty()) main.name = "main";
            main.dir = main_dir;
            main.registered = true;
            main.include_dirs.push_back(".");
            // Collect sources from the directory (non-recursive, plus common subdirs).
            for (const char* pat : {"*.c", "*.cpp", "*.cc", "*.cxx", "*.S", "*.s"}) {
                // simple glob via directory_iterator
                for (auto& e : fs::directory_iterator(fs::u8path(main_dir), ec)) {
                    if (!e.is_regular_file()) continue;
                    std::string fn = e.path().filename().u8string();
                    auto match = [&](const char* p){
                        std::string pp(p+1); // "*.c" -> ".c"
                        return fn.size() >= pp.size() && fn.compare(fn.size()-pp.size(), pp.size(), pp) == 0;
                    };
                    if (match(pat)) main.srcs.push_back(fn);
                }
            }
            // Also look into common src subdirs if present
            for (const char* sub : {"src", "main"}) {
                fs::path sd = fs::u8path(main_dir) / sub;
                if (!fs::is_directory(sd, ec)) continue;
                for (auto& e : fs::recursive_directory_iterator(sd, ec)) {
                    if (!e.is_regular_file()) continue;
                    std::string ext = e.path().extension().u8string();
                    if (ext==".c"||ext==".cpp"||ext==".cc"||ext==".cxx"||ext==".S"||ext==".s")
                        main.srcs.push_back(fs::relative(e.path(), fs::u8path(main_dir), ec).u8string());
                }
            }
            if (main.srcs.empty()) {
                // last resort: recursive scan
                for (auto& e : fs::recursive_directory_iterator(fs::u8path(main_dir), ec)) {
                    if (!e.is_regular_file()) continue;
                    std::string ext = e.path().extension().u8string();
                    if (ext==".c"||ext==".cpp"||ext==".cc"||ext==".cxx"||ext==".S"||ext==".s")
                        main.srcs.push_back(fs::relative(e.path(), fs::u8path(main_dir), ec).u8string());
                }
            }
            // de-dup
            std::sort(main.srcs.begin(), main.srcs.end());
            main.srcs.erase(std::unique(main.srcs.begin(), main.srcs.end()), main.srcs.end());
        } else {
            if (!evaluate_dir(main_dir, main, error)) return false;
            main.registered = true;
        }
        // The application's own component is always "main", as in ESP-IDF, whatever its folder is called.
        main.name = "main";
        main_ = main.name;
        registered_[main.name] = main;

        if (project_.components.empty()) {
            expand(main_, build, error);
        } else {
            // Explicit component list (e.g. bootloader subproject COMPONENTS): seed from it.
            for (const std::string& name : project_.components) {
                if (name.empty()) continue;
                std::string e2;
                expand(name, build, e2);
                if (!e2.empty()) {
                    // Components in an explicit list may be absent/not registered for this target (e.g. esp_tee).
                    if (e2.find("unknown name") != std::string::npos || e2.find("not registered") != std::string::npos) {
                        continue;
                    }
                    error = e2;
                    return false;
                }
            }
            // Ensure main is present.
            if (std::none_of(build.begin(), build.end(), [&](const cmake::Component& c){ return c.name == main_; })) {
                expand(main_, build, error);
            }
        }
        if (!error.empty()) return false;
        // The components are evaluated again with the components of the build known, as ESP-IDF does
        // for the component files after the requirements are resolved.
        session_.full_build = true;
        std::string names;
        for (const cmake::Component& c : build) names += (names.empty() ? "" : ";") + c.name;
        session_.props["build:BUILD_COMPONENTS"] = names;
        for (cmake::Component& c : build) {
            cmake::Component full;
            if (!session_.component(c.dir, full, error)) return false;
            // A second CMake evaluation derives the name from the directory again.
            // Keep the resolved identity so src/ is compiled only as the main component.
            if (c.name == main_) full.name = main_;
            c = full;
        }
        return true;
    }

private:
    const Project& project_;
    cmake::Session session_;
    std::map<std::string, cmake::Component> registered_;  // evaluated components by name
    std::set<std::string> seen_;                           // __COMPONENT_TARGETS_SEEN
    std::string main_;

    std::string p_main() const { return project_.main_dir; }

    bool evaluate_dir(const std::string& dir, cmake::Component& out, std::string& error) {
        return session_.component(dir, out, error);
    }

    bool has_cmakelists(const std::string& dir) const {
        std::error_code ec;
        return fs::is_regular_file(fs::u8path(dir) / "CMakeLists.txt", ec);
    }

    // Component by name: project components, extra dirs, then IDF components.
    bool find(const std::string& name, cmake::Component& out, std::string& error) {
        const auto it = registered_.find(name);
        if (it != registered_.end()) {
            out = it->second;
            return true;
        }
        std::vector<std::string> candidates;
        if (!project_.project_dir.empty()) {
            candidates.push_back((fs::u8path(project_.project_dir) / "components" / name).u8string());
            candidates.push_back((fs::u8path(project_.project_dir) / "managed_components" / name).u8string());
            // managed_components often named like espressif__led_strip
        }
        for (const auto& extra : project_.extra_component_dirs) {
            candidates.push_back((fs::u8path(extra) / name).u8string());
            if (fs::u8path(extra).filename().u8string() == name) candidates.push_back(extra);
        }
        // scan managed_components with vendor__name pattern
        if (!project_.project_dir.empty()) {
            std::error_code ec;
            for (auto& e : fs::directory_iterator(fs::u8path(project_.project_dir) / "managed_components", ec)) {
                if (!e.is_directory()) continue;
                std::string fn = e.path().filename().u8string();
                // match exact name or vendor__name
                if (fn == name || (fn.size() > name.size() + 2 && fn.rfind("__" + name) == fn.size() - name.size() - 2))
                    candidates.push_back(e.path().u8string());
            }
        }
        candidates.push_back((fs::u8path(project_.idf_root) / "components" / name).u8string());
        // bootloader subproject components (e.g. micro-ecc)
        if (project_.bootloader) {
            candidates.push_back((fs::u8path(project_.idf_root) / "components/bootloader/subproject/components" / name).u8string());
        }

        std::string dir;
        for (const auto& cand : candidates) {
            if (has_cmakelists(cand)) { dir = cand; break; }
        }
        if (dir.empty()) {
            error = "Failed to resolve component '" + name + "': unknown name.";
            return false;
        }
        cmake::Component c;
        if (!evaluate_dir(dir, c, error)) return false;
        if (!c.registered) {
            // some dirs exist but are not components in this context; keep searching
            error = "Failed to resolve component '" + name + "': component not registered.";
            return false;
        }
        registered_[name] = c;
        out = c;
        return true;
    }

    // ESP-IDF's __build_expand_requirements: children first, then the component itself.
    void expand(const std::string& name, std::vector<cmake::Component>& build, std::string& error) {
        if (!error.empty() || seen_.count(name)) return;
        seen_.insert(name);
        cmake::Component self;
        if (!find(name, self, error)) return;

        std::vector<std::string> reqs = self.requires_public;
        reqs.insert(reqs.end(), project_.requires_common.begin(), project_.requires_common.end());
        std::vector<std::string> public_reqs;
        for (const std::string& r : reqs) {
            const std::string n = strip(r);
            if (n == name || std::find(public_reqs.begin(), public_reqs.end(), n) != public_reqs.end()) continue;
            public_reqs.push_back(n);
        }
        for (const std::string& r : public_reqs) {
            cmake::Component dep;
            if (!find(r, dep, error)) return;
            expand(r, build, error);
            if (!error.empty()) return;
        }
        for (const std::string& r : self.requires_private) {
            const std::string n = strip(r);
            cmake::Component dep;
            if (!find(n, dep, error)) return;
            expand(n, build, error);
            if (!error.empty()) return;
        }
        if (std::none_of(build.begin(), build.end(), [&](const cmake::Component& b) { return b.name == name; })) {
            build.push_back(self);
        }
    }

    // "idf::name" is the name of the component "name" in the build.
    static std::string strip(const std::string& r) {
        return r.rfind("idf::", 0) == 0 ? r.substr(5) : r;
    }
};

} // namespace

bool resolve(const Project& project, std::vector<cmake::Component>& build, std::string& error) {
    build.clear();
    Resolver r(project);
    return r.run(build, error);
}


static bool component_has_archive(const cmake::Component& c) {
    if (!c.registered) return false;
    if (!c.srcs.empty() || !c.target_sources.empty()) return true;
    // src_dirs means sources may be discovered at generate time.
    if (!c.src_dirs.empty()) return true;
    return false;
}

static std::string lib_node(const std::string& name) { return "__idf_" + name; }
static std::string alias_node(const std::string& name) { return "idf::" + name; }

std::vector<LinkItem> ldgen_link_order(const Project& project,
                                       const std::vector<cmake::Component>& build) {
    std::map<std::string, const cmake::Component*> by_name;
    for (const auto& c : build) by_name[c.name] = &c;

    // Prebuilt target name -> prebuilt.
    std::map<std::string, const cmake::Component::Prebuilt*> prebuilts;
    std::map<std::string, std::string> prebuilt_owner; // prebuilt name -> component name
    for (const auto& c : build) {
        for (const auto& pb : c.prebuilt) {
            prebuilts[pb.name] = &pb;
            prebuilt_owner[pb.name] = c.name;
        }
    }

    auto is_component = [&](const std::string& name) { return by_name.count(name) > 0; };

    // Resolve a dependency name to the node name used in the walk.
    auto resolve_dep = [&](const std::string& raw) -> std::string {
        if (raw.rfind("idf::", 0) == 0) return raw; // already alias
        if (raw.rfind("__idf_", 0) == 0) return raw; // already lib
        // prebuilt target?
        if (prebuilts.count(raw)) return raw;
        // component name
        if (is_component(raw)) return lib_node(raw);
        // maybe a plain prebuilt/lib name we don't know - keep as-is
        return raw;
    };

    auto component_link_deps = [&](const cmake::Component& c) {
        std::vector<std::string> out;
        auto add_name = [&](const std::string& raw) {
            // skip generator expressions and flags
            if (raw.empty() || raw[0] == '-' || raw.find("$<") != std::string::npos) return;
            std::string n = resolve_dep(raw);
            // only follow nodes we know: build components or declared prebuilts
            if (n.rfind("idf::", 0) == 0) { if (is_component(n.substr(5))) out.push_back(n); return; }
            if (n.rfind("__idf_", 0) == 0) { if (is_component(n.substr(6))) out.push_back(n); return; }
            if (prebuilts.count(n)) { out.push_back(n); return; }
            // unknown plain name - keep (could be a toolchain/prebuilt lib name like stdc++)
            out.push_back(n);
        };
        auto add_comp = [&](const std::string& raw) {
            if (raw.empty()) return;
            if (is_component(raw)) out.push_back(lib_node(raw));
            else if (prebuilts.count(raw)) out.push_back(raw);
        };
        // common minus self
        for (const std::string& r : project.requires_common) { if (r != c.name) add_comp(r); }
        // own public
        for (const std::string& r : c.requires_public) add_comp(r);
        for (const std::string& r : c.optional_public) add_comp(r); // only in build
        // common minus self again
        for (const std::string& r : project.requires_common) { if (r != c.name) add_comp(r); }
        // own private
        for (const std::string& r : c.requires_private) add_comp(r);
        for (const std::string& r : c.optional_private) add_comp(r); // only in build
        // prebuilt/link targets referenced by this component
        for (const std::string& r : c.link_libraries) add_name(r);
        return out;
    };

    auto prebuilt_deps = [&](const cmake::Component::Prebuilt& pb) {
        std::vector<std::string> out;
        for (const std::string& r : pb.needs) {
            if (r.empty()) continue;
            if (is_component(r)) out.push_back(lib_node(r));
            else if (prebuilts.count(r)) out.push_back(r);
        }
        return out;
    };

    std::vector<LinkItem> result;
    std::set<std::string> seen;

    std::function<void(const std::string&)> visit = [&](const std::string& node) {
        if (!seen.insert(node).second) return;

        // Emit node itself.
        if (node.rfind("idf::", 0) == 0) {
            std::string name = node.substr(5);
            auto it = by_name.find(name);
            if (it != by_name.end()) {
                result.push_back({LinkItemKind::Component, name, "lib" + name + ".a", component_has_archive(*it->second)});
            }
        } else if (node.rfind("__idf_", 0) == 0) {
            std::string name = node.substr(6);
            auto it = by_name.find(name);
            if (it != by_name.end()) {
                result.push_back({LinkItemKind::Component, name, "lib" + name + ".a", component_has_archive(*it->second)});
            }
            // unknown __idf_ node: skip
        } else if (prebuilts.count(node)) {
            const auto* pb = prebuilts[node];
            std::string base = pb->path;
            auto pos = base.find_last_of("/\\");
            if (pos != std::string::npos) base = base.substr(pos + 1);
            result.push_back({LinkItemKind::Prebuilt, node, base, true});
        }
        // plain non-target names are not emitted (ldgen only emits TARGET_FILEs).

        // Recurse into deps.
        if (node.rfind("idf::", 0) == 0 || node.rfind("__idf_", 0) == 0) {
            std::string name = node.rfind("idf::", 0) == 0 ? node.substr(5) : node.substr(6);
            auto it = by_name.find(name);
            if (it != by_name.end()) {
                for (const std::string& dep : component_link_deps(*it->second)) visit(dep);
            }
        } else if (prebuilts.count(node)) {
            for (const std::string& dep : prebuilt_deps(*prebuilts[node])) visit(dep);
        }
    };

    // exe links to all build components in postorder as aliases
    for (const auto& c : build) {
        visit(alias_node(c.name));
    }
    return result;
}

} // namespace idf
