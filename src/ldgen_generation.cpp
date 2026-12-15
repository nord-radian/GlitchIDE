#include "ldgen.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <optional>

namespace ldgen {

namespace {

// ---------------------------------------------------------------- entities

enum Spec { kNone = 0, kArchive = 1, kObj = 2, kSymbol = 3 };

struct Entity {
    std::string archive, obj, symbol;  // "" when not given
    int spec = kNone;

    const std::string& field(int s) const {
        static const std::string empty;
        if (s == kArchive) return archive;
        if (s == kObj) return obj;
        if (s == kSymbol) return symbol;
        return empty;
    }
    bool operator==(const Entity& o) const {
        return spec == o.spec && archive == o.archive && obj == o.obj && symbol == o.symbol;
    }
    bool operator<(const Entity& o) const {
        if (spec < o.spec) return true;
        if (spec != o.spec) return false;
        for (int s = kNone; s <= kSymbol; ++s) {
            const std::string& a = field(s);
            const std::string& b = o.field(s);
            if (a != b) return a < b;
        }
        return false;
    }
};

// Entity from the given parts; "*" and "" mean not specified. Fails for combinations IDF does not allow.
bool make_entity(const std::string& archive, const std::string& obj, const std::string& symbol, Entity& out,
                 std::string& error) {
    const bool a = !archive.empty() && archive != "*";
    const bool o = !obj.empty() && obj != "*";
    const bool s = !symbol.empty() && symbol != "*";
    out = Entity{archive, obj, symbol, kNone};
    if (!a && !o && !s) out.spec = kNone;
    else if (a && !o && !s) out.spec = kArchive;
    else if (a && o && !s) out.spec = kObj;
    else if (a && o && s) out.spec = kSymbol;
    else {
        error = "Invalid arguments '(" + archive + ", " + obj + ", " + symbol + ")'";
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- object name matching

bool wildcard(const std::string& name, const std::string& pat, std::size_t n = 0, std::size_t p = 0) {
    while (p < pat.size()) {
        if (pat[p] == '*') {
            for (std::size_t k = n; k <= name.size(); ++k) {
                if (wildcard(name, pat, k, p + 1)) return true;
            }
            return false;
        }
        if (n >= name.size()) return false;
        if (pat[p] != '?' && pat[p] != name[n]) return false;
        ++n;
        ++p;
    }
    return n == name.size();
}

std::vector<std::string> filter(const std::vector<std::string>& names, const std::string& pat) {
    std::vector<std::string> out;
    for (const std::string& n : names) {
        if (wildcard(n, pat)) out.push_back(n);
    }
    return out;
}

// ---------------------------------------------------------------- archives

std::uint32_t le32(const std::vector<std::uint8_t>& b, std::size_t at) {
    return b[at] | (b[at + 1] << 8) | (b[at + 2] << 16) | (std::uint32_t(b[at + 3]) << 24);
}

std::uint16_t le16(const std::vector<std::uint8_t>& b, std::size_t at) {
    return static_cast<std::uint16_t>(b[at] | (b[at + 1] << 8));
}

std::string cstr(const std::vector<std::uint8_t>& b, std::size_t at) {
    std::size_t e = at;
    while (e < b.size() && b[e] != 0) ++e;
    return std::string(b.begin() + static_cast<std::ptrdiff_t>(at), b.begin() + static_cast<std::ptrdiff_t>(e));
}

// Section names of an ELF32 little-endian object, in index order, without the null section.
bool elf_section_names(const std::vector<std::uint8_t>& f, std::size_t base, std::size_t size,
                       std::vector<std::string>& names) {
    if (size < 52 || f.size() < base + size || std::memcmp(f.data() + base, "\x7f" "ELF", 4) != 0) return false;
    if (f[base + 4] != 1 || f[base + 5] != 1) return false;
    const std::size_t shoff = le32(f, base + 32);
    const std::size_t shentsize = le16(f, base + 46);
    const std::size_t shnum = le16(f, base + 48);
    const std::size_t shstrndx = le16(f, base + 50);
    if (shentsize < 40 || shstrndx >= shnum || shoff + shnum * shentsize > size) return false;
    const std::size_t strsh = base + shoff + shstrndx * shentsize;
    const std::size_t stroff = base + le32(f, strsh + 16);
    const std::size_t strsize = le32(f, strsh + 20);
    if (stroff + strsize > base + size) return false;
    for (std::size_t i = 1; i < shnum; ++i) {
        const std::size_t sh = base + shoff + i * shentsize;
        const std::size_t nameoff = le32(f, sh);
        if (stroff + nameoff >= stroff + strsize) return false;
        names.push_back(cstr(f, stroff + nameoff));
    }
    return true;
}

} // namespace

bool read_library(const std::string& path, Library& out, std::string& error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "не открыта библиотека: " + path;
        return false;
    }
    const std::vector<std::uint8_t> f((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (f.size() < 8 || std::memcmp(f.data(), "!<arch>\n", 8) != 0) {
        error = "не архив ar: " + path;
        return false;
    }
    out.name = std::filesystem::path(path).filename().string();
    out.objects.clear();
    std::string longnames;
    std::size_t pos = 8;
    while (pos + 60 <= f.size()) {
        std::string name = std::string(f.begin() + static_cast<std::ptrdiff_t>(pos), f.begin() + static_cast<std::ptrdiff_t>(pos + 16));
        const std::string sizetext = std::string(f.begin() + static_cast<std::ptrdiff_t>(pos + 48), f.begin() + static_cast<std::ptrdiff_t>(pos + 58));
        const std::size_t size = std::strtoull(sizetext.c_str(), nullptr, 10);
        std::size_t data = pos + 60;
        if (data + size > f.size()) {
            error = "повреждённый архив: " + path;
            return false;
        }
        pos = data + size + (size % 2);
        if (name.rfind("//", 0) == 0) {
            longnames.assign(f.begin() + static_cast<std::ptrdiff_t>(data), f.begin() + static_cast<std::ptrdiff_t>(data + size));
            continue;
        }
        if (name.rfind("/", 0) == 0 && name.size() > 1 && std::isdigit(static_cast<unsigned char>(name[1]))) {
            const std::size_t off = std::strtoull(name.c_str() + 1, nullptr, 10);
            std::size_t e = longnames.find("/\n", off);
            if (off >= longnames.size() || e == std::string::npos) {
                error = "повреждённая таблица имён в " + path;
                return false;
            }
            name = longnames.substr(off, e - off);
        } else if (name.rfind("#1/", 0) == 0) {
            const std::size_t len = std::strtoull(name.c_str() + 3, nullptr, 10);
            name = std::string(f.begin() + static_cast<std::ptrdiff_t>(data), f.begin() + static_cast<std::ptrdiff_t>(data + len));
            data += len;
        } else if (name == "/" || name == "/               ") {
            continue;
        } else {
            const std::size_t slash = name.find('/');
            if (slash != std::string::npos) name = name.substr(0, slash);
        }
        std::vector<std::string> sections;
        if (elf_section_names(f, data, size, sections)) {
            out.objects[name] = std::move(sections);
        }
    }
    return true;
}

namespace {

struct Db {
    std::map<std::string, const Library*> libs;

    // Object of an archive matching `obj` as ldgen does: obj.*.o, obj.o, obj.*.obj, obj.obj.
    bool match_obj(const std::string& archive, const std::string& obj, std::string& found, std::string& error) const {
        auto it = libs.find(archive);
        if (it == libs.end()) return false;
        std::vector<std::string> names;
        for (const auto& [n, sec] : it->second->objects) names.push_back(n);
        std::vector<std::string> matches;
        for (const char* suffix : {".*.o", ".o", ".*.obj", ".obj"}) {
            for (const std::string& m : filter(names, obj + suffix)) matches.push_back(m);
        }
        if (matches.size() > 1) {
            error = "Multiple matches for object: '" + archive + ": " + obj + "'";
            return false;
        }
        if (matches.empty()) return false;
        found = matches[0];
        return true;
    }

    std::vector<std::string> sections_of(const std::string& archive, const std::string& obj, std::string& error) const {
        std::string found;
        if (!match_obj(archive, obj, found, error)) return {};
        return libs.at(archive)->objects.at(found);
    }
};

// ---------------------------------------------------------------- placements

struct Node;

struct Placement {
    Node* node = nullptr;
    std::vector<std::string> sections;
    bool sections_is_key = false;   // `sections` is the key the placement was created with (a frozenset in ldgen)
    std::string target;
    std::vector<EntryFlag> flags;
    std::set<Placement*> exclusions;
    std::vector<Placement*> subplacements;
    bool force = false;
    bool explicit_ = false;
    bool mutable_ = false;
    Placement* basis = nullptr;

    bool is_significant() const {
        bool significant = !basis || target != basis->target || (!flags.empty() && basis->flags.empty()) ||
                           (flags.empty() && !basis->flags.empty()) || (mutable_ && !basis->mutable_) || force;
        if (significant && !explicit_ && sections.empty()) significant = false;
        return significant;
    }
    void force_significant() {
        if (!is_significant()) {
            force = true;
            if (basis) basis->exclusions.insert(this);
        }
    }
    void add_subplacement(Placement* p) {
        if (std::find(subplacements.begin(), subplacements.end(), p) == subplacements.end()) subplacements.push_back(p);
    }
};

using Key = std::set<std::string>;

struct Node {
    int depth = 0;  // 0 root, 1 archive, 2 object, 3 symbol
    std::string name;
    Node* parent = nullptr;
    Entity entity;
    std::vector<std::unique_ptr<Node>> children;
    std::map<Key, Placement*> placements;
    std::vector<Key> subplacements;
};

// Owns the placements and the entity tree of one generation.
class Tree {
public:
    explicit Tree(const Db& db) : db_(db) {
        root_ = std::make_unique<Node>();
        root_->depth = 0;
        root_->entity = Entity{"", "", "", kNone};
    }

    Node* root() { return root_.get(); }

    Placement* make(Node* node, const std::vector<std::string>& sections, bool sections_is_key, const std::string& target,
                    const std::vector<EntryFlag>& flags, bool explicit_, bool force, bool dryrun, bool mutable_) {
        pool_.push_back(std::make_unique<Placement>());
        Placement* p = pool_.back().get();
        p->node = node;
        p->sections = sections;
        p->sections_is_key = sections_is_key;
        p->target = target;
        p->flags = flags;
        p->explicit_ = explicit_;
        p->force = force;
        p->mutable_ = mutable_;
        Node* parent = node->parent;
        Placement* candidate = nullptr;
        Key key(sections.begin(), sections.end());
        while (parent) {
            auto it = parent->placements.find(key);
            if (it != parent->placements.end()) candidate = it->second;
            if (candidate && candidate->is_significant()) break;
            parent = parent->parent;
        }
        p->basis = candidate;
        if (p->is_significant() && !dryrun && p->basis) p->basis->exclusions.insert(p);
        return p;
    }

    Placement* self_placement(Node* node, const Key& key, const std::string& target, const std::vector<EntryFlag>& flags,
                              bool explicit_, bool force, bool mutable_) {
        Placement* p = make(node, std::vector<std::string>(key.begin(), key.end()), true, target, flags, explicit_, force,
                            false, mutable_);
        node->placements[key] = p;
        return p;
    }

    Node* add_child(Node* node, const Entity& entity, std::string& error) {
        const int child_spec = node->entity.spec + 1;
        if (child_spec > kSymbol) {
            error = "entity depth exceeded";
            return nullptr;
        }
        const std::string& name = entity.field(child_spec);
        if (name.empty() || name == "*") {
            error = "entity name required";
            return nullptr;
        }
        for (auto& c : node->children) {
            if (c->name == name) return c.get();
        }
        auto child = std::make_unique<Node>();
        child->depth = node->depth + 1;
        child->name = name;
        child->parent = node;
        if (child->depth == 1) {
            make_entity(name, "", "", child->entity, error);
        } else if (child->depth == 2) {
            make_entity(node->name, name, "", child->entity, error);
        } else {
            make_entity(node->parent->name, node->name, "", child->entity, error);
        }
        node->children.push_back(std::move(child));
        return node->children.back().get();
    }

    bool insert(Node* node, const Entity& entity, const Key& sections, const std::string& target,
                const std::vector<EntryFlag>& flags, bool mutable_, std::string& error) {
        if (node->entity.spec == entity.spec) {
            self_placement(node, sections, target, flags, true, false, mutable_);
            return true;
        }
        if (node->depth == 2) return object_child(node, entity, sections, target, flags, mutable_, error);
        Node* child = add_child(node, entity, error);
        if (!child) return false;
        return insert(child, entity, sections, target, flags, mutable_, error);
    }

    // Placement of a symbol inside an object: the object's sections are split so the symbol's section goes to the symbol's target.
    bool object_child(Node* node, const Entity& entity, const Key& sections, const std::string& target,
                      const std::vector<EntryFlag>& flags, bool mutable_, std::string& error) {
        Node* child = add_child(node, entity, error);
        if (!child) return false;
        Placement* sym = make(child, std::vector<std::string>(sections.begin(), sections.end()), true, target, flags, true,
                              false, true, mutable_);
        if (!sym->is_significant()) return true;

        bool has_obj = false;
        std::vector<std::string> obj_sections;
        auto it = node->placements.find(sections);
        if (it != node->placements.end()) {
            has_obj = true;
            obj_sections = it->second->sections;
        }
        if (!has_obj || obj_sections.empty() || (it != node->placements.end() && it->second->sections_is_key)) {
            std::vector<std::string> found = db_.sections_of(node->parent->name, node->name, error);
            if (!error.empty()) return false;
            obj_sections.clear();
            for (const std::string& s : sections) {
                for (const std::string& m : filter(found, s)) obj_sections.push_back(m);
            }
        }
        if (obj_sections.empty()) return true;

        const std::string& symbol = entity.symbol;
        std::vector<std::string> remove;
        std::vector<std::string> patterns;
        for (const std::string& s : sections) {
            if (s.find(".*") == std::string::npos) continue;
            remove.push_back(replace_all(s, ".*", "." + symbol));
            patterns.push_back(replace_all(s, ".*", "." + symbol + ".*"));
        }
        for (const std::string& pat : patterns) {
            for (const std::string& m : filter(obj_sections, pat)) remove.push_back(m);
        }
        std::vector<std::string> filtered;
        for (const std::string& s : obj_sections) {
            if (std::find(remove.begin(), remove.end(), s) == remove.end()) filtered.push_back(s);
        }
        const std::set<std::string> filtered_set(filtered.begin(), filtered.end());
        const std::set<std::string> obj_set(obj_sections.begin(), obj_sections.end());
        if (filtered_set == obj_set) return true;

        if (sym->basis) {
            bool subplace = false;
            Placement* obj_placement = nullptr;
            auto oit = node->placements.find(sections);
            if (oit != node->placements.end()) {
                obj_placement = oit->second;
            } else {
                obj_placement = self_placement(node, sections, sym->basis->target, {}, false, false, mutable_);
                if (obj_placement->basis && !obj_placement->basis->flags.empty()) subplace = true;
            }
            if (subplace) {
                obj_placement->basis->add_subplacement(obj_placement);
                node->subplacements.push_back(sections);
            } else {
                obj_placement->force_significant();
            }
            obj_placement->sections = filtered;
            obj_placement->sections_is_key = false;
            sym->basis = obj_placement;
        }
        sym->sections = remove;
        sym->sections_is_key = false;
        child->placements[sections] = sym;
        return true;
    }

    static std::string replace_all(std::string s, const std::string& from, const std::string& to) {
        std::size_t at = 0;
        while ((at = s.find(from, at)) != std::string::npos) {
            s.replace(at, from.size(), to);
            at += to.size();
        }
        return s;
    }

    // Output commands of a node and its children, the order ldgen uses.
    void commands(Node* node, Commands& out, bool non_contiguous) {
        node_commands(node, out, non_contiguous);
        std::vector<Node*> kids;
        for (auto& c : node->children) kids.push_back(c.get());
        std::sort(kids.begin(), kids.end(), [](const Node* a, const Node* b) { return a->name < b->name; });
        for (Node* k : kids) commands(k, out, non_contiguous);
    }

private:
    const Db& db_;
    std::unique_ptr<Node> root_;
    std::vector<std::unique_ptr<Placement>> pool_;

    std::vector<Key> output_keys(Node* node) const {
        std::vector<Key> keys;
        for (const auto& [k, p] : node->placements) {
            if (node->depth == 2 && std::find(node->subplacements.begin(), node->subplacements.end(), k) != node->subplacements.end()) {
                continue;
            }
            keys.push_back(k);
        }
        if (node->depth == 2) {
            auto joined = [](const Key& k) {
                std::string s;
                for (const std::string& x : k) s += (s.empty() ? "" : " ") + x;
                return s;
            };
            std::stable_sort(keys.begin(), keys.end(), [&](const Key& a, const Key& b) { return joined(a) < joined(b); });
        }
        return keys;
    }

    void node_commands(Node* node, Commands& out, bool non_contiguous) {
        for (const Key& key : output_keys(node)) {
            Placement* p = node->placements.at(key);
            if (!p->is_significant()) continue;
            bool tied = false;
            bool keep = false;
            std::optional<std::pair<std::string, std::string>> sort;
            std::vector<EntryFlag> surround;
            for (const EntryFlag& f : p->flags) {
                if (f.kind == EntryFlag::Kind::Keep) {
                    keep = true;
                } else if (f.kind == EntryFlag::Kind::Sort) {
                    sort = std::make_pair(f.first, f.second);
                } else {
                    if (non_contiguous && f.kind == EntryFlag::Kind::Surround) tied = true;
                    surround.push_back(f);
                }
            }
            for (const EntryFlag& f : surround) {
                if (!f.pre) continue;
                out[p->target].push_back(surround_rule(f, true, tied, p->mutable_));
            }
            std::set<std::string> command_sections(p->sections.begin(), p->sections.end());
            std::set<Entity> excl;
            for (Placement* e : p->exclusions) excl.insert(e->node->entity);
            out[p->target].push_back(input_rule(p->node->entity, command_sections, excl, keep, sort, tied, p->mutable_));
            for (Placement* sub : p->subplacements) {
                if (sub->flags.empty() && !sub->explicit_) {
                    std::set<std::string> ss(sub->sections.begin(), sub->sections.end());
                    std::set<Entity> se;
                    for (Placement* e : sub->exclusions) se.insert(e->node->entity);
                    out[p->target].push_back(input_rule(sub->node->entity, ss, se, keep, sort, tied, p->mutable_));
                }
            }
            for (const EntryFlag& f : surround) {
                if (!f.post) continue;
                out[p->target].push_back(surround_rule(f, false, tied, p->mutable_));
            }
        }
    }

    static Rule surround_rule(const EntryFlag& f, bool pre, bool tied, bool mutable_) {
        (void)pre;
        Rule r;
        r.tied = tied;
        r.mutable_ = mutable_;
        if (f.kind == EntryFlag::Kind::Surround) {
            r.text = "_" + f.symbol + "_" + (pre ? "start" : "end") + " = ABSOLUTE(.);";
        } else {
            r.text = ". = ALIGN(" + f.alignment + ");";
        }
        return r;
    }

    static Rule input_rule(const Entity& entity, const std::set<std::string>& sections, const std::set<Entity>& excl,
                           bool keep, const std::optional<std::pair<std::string, std::string>>& sort, bool tied,
                           bool mutable_) {
        std::string sections_string;
        if (!sections.empty()) {
            std::vector<std::string> excl_strings;
            for (const Entity& e : excl) {
                if (e.spec == kArchive) excl_strings.push_back("*" + e.archive);
                else excl_strings.push_back("*" + e.archive + ":" + e.obj + ".*");
            }
            std::vector<std::string> strs;
            if (!excl_strings.empty()) {
                std::string ex = "EXCLUDE_FILE(";
                for (std::size_t i = 0; i < excl_strings.size(); ++i) ex += (i ? " " : "") + excl_strings[i];
                ex += ")";
                for (const std::string& s : sections) strs.push_back(ex + " " + s);
            } else {
                strs.assign(sections.begin(), sections.end());
            }
            if (sort) {
                const std::string& a = sort->first;
                const std::string& b = sort->second;
                std::string pattern;
                if (b.empty()) {
                    if (a.empty()) pattern = "SORT({})";
                    else if (a == "name") pattern = "SORT_BY_NAME({})";
                    else if (a == "alignment") pattern = "SORT_BY_ALIGNMENT({})";
                    else pattern = "SORT_BY_INIT_PRIORITY({})";
                } else if (a == "name" && b == "alignment") pattern = "SORT_BY_NAME(SORT_BY_ALIGNMENT({}))";
                else if (a == "alignment" && b == "name") pattern = "SORT_BY_ALIGNMENT(SORT_BY_NAME({}))";
                else if (a == "name" && b == "name") pattern = "SORT_BY_NAME(SORT_BY_NAME({}))";
                else pattern = "SORT_BY_ALIGNMENT(SORT_BY_ALIGNMENT({}))";
                for (std::string& s : strs) s = replace_all(pattern, "{}", s);
            }
            sections_string = "(";
            for (std::size_t i = 0; i < strs.size(); ++i) sections_string += (i ? " " : "") + strs[i];
            sections_string += ")";
        }
        std::string entry;
        if (entity.spec == kNone) entry = "*" + sections_string;
        else if (entity.spec == kArchive) entry = "*" + entity.archive + ":" + sections_string;
        else entry = "*" + entity.archive + ":" + entity.obj + ".*" + sections_string;
        Rule r;
        r.text = keep ? "KEEP(" + entry + ")" : entry;
        r.tied = tied;
        r.mutable_ = mutable_;
        return r;
    }
};

} // namespace

// ---------------------------------------------------------------- generation

namespace {

using Key4 = std::tuple<std::string, std::string, std::string, std::set<std::string>>;

struct EntityMapping {
    Entity entity;
    std::set<std::string> sections;
    std::string target;
    std::vector<EntryFlag> flags;
};

std::set<std::string> sections_strings(const Fragment& f) {
    std::set<std::string> out;
    for (const std::string& e : f.sections) {
        std::string nosym;
        for (char c : e) {
            if (c != '+') nosym += c;
        }
        out.insert(nosym);
        std::string star;
        for (char c : e) {
            if (c == '+') star += ".*";
            else star += c;
        }
        out.insert(star);
    }
    return out;
}

} // namespace

bool Generation::add_fragments(const std::vector<Fragment>& fragments, std::string& error) {
    for (const Fragment& f : fragments) {
        std::map<std::string, Fragment>* dst = nullptr;
        if (f.kind == FragmentKind::Scheme) dst = &schemes_;
        else if (f.kind == FragmentKind::Sections) dst = &placements_;
        else dst = &mappings_;
        if (dst->count(f.name)) {
            error = "Duplicate definition of fragment '" + f.name + "' found in " + (*dst)[f.name].path + " and " + f.path + ".";
            return false;
        }
        (*dst)[f.name] = f;
        if (f.kind == FragmentKind::Mapping) mapping_order_.push_back(f.name);
    }
    return true;
}

bool Generation::generate(const std::vector<Library>& libraries, bool non_contiguous_sram, Commands& out,
                          std::string& error) {
    Db db;
    for (const Library& l : libraries) db.libs[l.name] = &l;

    // scheme name -> target -> sections fragments
    std::map<std::string, std::map<std::string, std::vector<const Fragment*>>> scheme_dict;
    for (const auto& [sname, scheme] : schemes_) {
        auto& bucket_map = scheme_dict[sname];
        for (const auto& [sections_name, target] : scheme.scheme) {
            auto it = placements_.find(sections_name);
            if (it == placements_.end()) {
                error = "Undefined reference to sections '" + sections_name + "'.";
                return false;
            }
            bucket_map[target].push_back(&it->second);
        }
        std::vector<std::pair<std::string, std::set<std::string>>> per_target;
        for (const auto& [target, frags] : bucket_map) {
            std::set<std::string> all;
            for (const Fragment* f : frags) {
                all.insert(f->sections.begin(), f->sections.end());
            }
            per_target.emplace_back(target, all);
        }
        for (std::size_t i = 0; i < per_target.size(); ++i) {
            for (std::size_t j = i + 1; j < per_target.size(); ++j) {
                std::vector<std::string> inter;
                std::set_intersection(per_target[i].second.begin(), per_target[i].second.end(), per_target[j].second.begin(),
                                      per_target[j].second.end(), std::back_inserter(inter));
                if (!inter.empty()) {
                    error = "Sections mapped to multiple targets.";
                    return false;
                }
            }
        }
    }

    // (entity, sections) -> mapping, in insertion order
    std::vector<EntityMapping> mappings;
    std::map<Key4, std::size_t> index;
    for (const std::string& mname : mapping_order_) {
        const Fragment& m = mappings_.at(mname);
        for (const MappingEntry& me : m.entries) {
            const auto& [obj, symbol, scheme_name] = me;
            Entity entity;
            if (!make_entity(m.archive, obj, symbol, entity, error)) return false;
            std::vector<Flag> fl;
            bool has_flags = m.flags.count(me) > 0;
            if (has_flags) fl = m.flags.at(me);
            auto sit = scheme_dict.find(scheme_name);
            if (has_flags) {
                for (const Flag& flag : fl) {
                    bool ok = false;
                    if (sit != scheme_dict.end()) {
                        auto tit = sit->second.find(flag.target);
                        if (tit != sit->second.end()) {
                            for (const Fragment* s : tit->second) {
                                if (s->name == flag.section) ok = true;
                            }
                        }
                    }
                    if (!ok) {
                        error = flag.section + "->" + flag.target + " not defined in scheme '" + scheme_name + "'";
                        return false;
                    }
                }
            }
            if (sit == scheme_dict.end()) continue;
            for (const auto& [target, sects] : sit->second) {
                for (const Fragment* section : sects) {
                    std::vector<EntryFlag> add;
                    if (has_flags) {
                        for (const Flag& flag : fl) {
                            if (flag.section == section->name && flag.target == target) {
                                add.insert(add.end(), flag.flags.begin(), flag.flags.end());
                            }
                        }
                    }
                    const std::set<std::string> strs = sections_strings(*section);
                    Key4 key{entity.archive, entity.obj, entity.symbol, strs};
                    auto found = index.find(key);
                    if (found == index.end()) {
                        index[key] = mappings.size();
                        mappings.push_back(EntityMapping{entity, strs, target, add});
                        continue;
                    }
                    EntityMapping& ex = mappings[found->second];
                    if (target != ex.target) {
                        error = "Sections mapped to multiple targets.";
                        return false;
                    }
                    if (!add.empty() || !ex.flags.empty()) {
                        if ((!add.empty() && ex.flags.empty()) || (add.empty() && !ex.flags.empty())) {
                            add.insert(add.end(), ex.flags.begin(), ex.flags.end());
                            ex.flags = add;
                        } else if (add == ex.flags) {
                        } else {
                            error = "Conflicting flags specified.";
                            return false;
                        }
                    }
                }
            }
        }
    }
    std::stable_sort(mappings.begin(), mappings.end(),
                     [](const EntityMapping& a, const EntityMapping& b) { return a.entity < b.entity; });

    Tree tree(db);
    for (const EntityMapping& m : mappings) {
        if (!tree.insert(tree.root(), m.entity, m.sections, m.target, m.flags, false, error)) return false;
    }
    tree.commands(tree.root(), out, non_contiguous_sram);
    return true;
}

// ---------------------------------------------------------------- linker script template

bool fill_template(const std::string& template_path, const Commands& commands, std::string& out, std::string& error) {
    std::ifstream in(template_path);
    if (!in) {
        error = "не открыт шаблон: " + template_path;
        return false;
    }
    struct Member {
        bool marker = false;
        std::string indent, target, literal;
        char kind = 0;  // 'a' arrays, 'm' mapping, 'u' mutable
    };
    std::vector<Member> members;
    std::string line;
    while (std::getline(in, line)) {
        const bool nl = !in.eof();
        Member mem;
        std::size_t p = 0;
        while (p < line.size() && (line[p] == ' ' || line[p] == '\t')) ++p;
        bool matched = false;
        if (p > 0) {
            std::string rest = line.substr(p);
            for (const auto& [word, kind] : std::initializer_list<std::pair<const char*, char>>{{"arrays", 'a'}, {"mapping", 'm'}, {"mutable", 'u'}}) {
                std::size_t q = 0;
                const std::string w = word;
                if (rest.compare(0, w.size(), w) != 0) continue;
                q = w.size();
                while (q < rest.size() && std::isspace(static_cast<unsigned char>(rest[q]))) ++q;
                if (q >= rest.size() || rest[q] != '[') continue;
                ++q;
                while (q < rest.size() && std::isspace(static_cast<unsigned char>(rest[q]))) ++q;
                std::size_t s = q;
                if (q >= rest.size() || !(std::isalpha(static_cast<unsigned char>(rest[q])) || rest[q] == '_')) continue;
                while (q < rest.size() && (std::isalnum(static_cast<unsigned char>(rest[q])) || rest[q] == '_')) ++q;
                std::string name = rest.substr(s, q - s);
                while (q < rest.size() && std::isspace(static_cast<unsigned char>(rest[q]))) ++q;
                if (q >= rest.size() || rest[q] != ']') continue;
                mem.marker = true;
                mem.indent = line.substr(0, p);
                mem.target = name;
                mem.kind = kind;
                matched = true;
                break;
            }
        }
        if (!matched) {
            mem.marker = false;
            mem.literal = line + (nl ? "\n" : "");
        }
        members.push_back(mem);
    }

    out = "/* Automatically generated file; DO NOT EDIT */\n/* Espressif IoT Development Framework Linker Script */\n";
    std::error_code ec;
    const std::filesystem::path real = std::filesystem::canonical(template_path, ec);
    out += "/* Generated from: " + (ec ? template_path : real.string()) + " */\n\n";
    for (const Member& mem : members) {
        if (!mem.marker) {
            out += mem.literal;
            continue;
        }
        auto it = commands.find(mem.target);
        if (it == commands.end()) continue;
        for (const Rule& r : it->second) {
            bool use = false;
            if (mem.kind == 'a') use = r.tied;
            else if (mem.kind == 'u') use = r.mutable_ && !r.tied;
            else use = !r.tied && !r.mutable_;
            if (use) out += mem.indent + r.text + "\n";
        }
    }
    return true;
}

} // namespace ldgen
