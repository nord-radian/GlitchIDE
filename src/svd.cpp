#include "svd.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <sstream>
#include <string_view>
#include <utility>

namespace fs = std::filesystem;

namespace svd {
namespace {

constexpr int kMaxDepth = 64;
constexpr int kMaxUp = 3;
constexpr std::uint64_t kMaxDim = 4096;

// ---------------------------------------------------------------- XML

struct Node {
    std::string name;
    std::vector<std::pair<std::string, std::string>> attrs;
    std::string text; // direct text, trimmed, inner whitespace collapsed to one space
    std::vector<Node> children;

    const Node* child(const std::string& tag) const {
        for (const Node& c : children) {
            if (c.name == tag) return &c;
        }
        return nullptr;
    }

    std::string child_text(const std::string& tag) const {
        const Node* c = child(tag);
        return c ? c->text : std::string();
    }

    std::string attr(const std::string& key) const {
        for (const auto& a : attrs) {
            if (a.first == key) return a.second;
        }
        return {};
    }
};

int digit_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

// Replaces the predefined entities and numeric character references. Unknown ones stay as written.
std::string unescape(std::string_view raw) {
    std::string out;
    for (std::size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] != '&') {
            out += raw[i];
            continue;
        }
        const std::size_t semi = raw.find(';', i);
        if (semi == std::string_view::npos || semi - i > 12) {
            out += raw[i];
            continue;
        }
        const std::string_view ent = raw.substr(i + 1, semi - i - 1);
        if (ent == "lt") {
            out += '<';
        } else if (ent == "gt") {
            out += '>';
        } else if (ent == "amp") {
            out += '&';
        } else if (ent == "quot") {
            out += '"';
        } else if (ent == "apos") {
            out += '\'';
        } else if (ent.size() > 1 && ent[0] == '#') {
            const bool hex = ent[1] == 'x' || ent[1] == 'X';
            const std::string_view digits = ent.substr(hex ? 2 : 1);
            std::uint64_t cp = 0;
            bool ok = !digits.empty();
            for (char c : digits) {
                const int base = hex ? 16 : 10;
                const int d = digit_value(c);
                if (d < 0 || d >= base) {
                    ok = false;
                    break;
                }
                cp = cp * static_cast<std::uint64_t>(base) + static_cast<std::uint64_t>(d);
                if (cp > 0x10FFFF) {
                    ok = false;
                    break;
                }
            }
            if (!ok) {
                out += raw[i];
                continue;
            }
            append_utf8(out, static_cast<std::uint32_t>(cp));
        } else {
            out += raw[i];
            continue;
        }
        i = semi;
    }
    return out;
}

std::string collapse(const std::string& s) {
    std::string out;
    bool space = false;
    for (char c : s) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            space = true;
            continue;
        }
        if (space && !out.empty()) out += ' ';
        space = false;
        out += c;
    }
    return out;
}

bool is_name_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == '.' || c == ':';
}

class XmlParser {
public:
    explicit XmlParser(const std::string& text) : s_(text) {}

    bool parse(Node& root, std::string& error) {
        if (!skip_misc() || at_end() || s_[p_] != '<') {
            if (error_.empty()) fail("нет корневого элемента");
            error = error_;
            return false;
        }
        if (!element(root, 0) || !skip_misc()) {
            error = error_;
            return false;
        }
        if (!at_end()) {
            fail("лишний текст после корневого элемента");
            error = error_;
            return false;
        }
        return true;
    }

private:
    const std::string& s_;
    std::size_t p_ = 0;
    std::string error_;

    bool at_end() const { return p_ >= s_.size(); }

    bool starts(std::string_view lit) const { return std::string_view(s_).substr(p_, lit.size()) == lit; }

    void skip_ws() {
        while (!at_end() && std::isspace(static_cast<unsigned char>(s_[p_]))) ++p_;
    }

    bool fail(const std::string& what) {
        const auto stop = static_cast<std::ptrdiff_t>(std::min(p_, s_.size()));
        const auto line = 1 + std::count(s_.begin(), s_.begin() + stop, '\n');
        error_ = "строка " + std::to_string(line) + ": " + what;
        return false;
    }

    bool skip_past(std::string_view end, std::size_t from) {
        const std::size_t at = s_.find(end, from);
        if (at == std::string::npos) return false;
        p_ = at + end.size();
        return true;
    }

    bool name(std::string& out) {
        const std::size_t start = p_;
        while (!at_end() && is_name_char(s_[p_])) ++p_;
        out = s_.substr(start, p_ - start);
        return !out.empty();
    }

    // Spaces, the XML declaration, comments and DOCTYPE: what may stand outside the root element.
    bool skip_misc() {
        for (;;) {
            skip_ws();
            if (starts("<?")) {
                if (!skip_past("?>", p_ + 2)) return fail("не закрыт <? ?>");
            } else if (starts("<!--")) {
                if (!skip_past("-->", p_ + 4)) return fail("не закрыт комментарий");
            } else if (starts("<!DOCTYPE")) {
                int brackets = 0;
                p_ += 9;
                for (;;) {
                    if (at_end()) return fail("не закрыт DOCTYPE");
                    const char c = s_[p_++];
                    if (c == '[') {
                        ++brackets;
                    } else if (c == ']') {
                        --brackets;
                    } else if (c == '>' && brackets <= 0) {
                        break;
                    }
                }
            } else {
                return true;
            }
        }
    }

    bool element(Node& n, int depth) {
        if (depth > kMaxDepth) return fail("слишком глубокая вложенность");
        ++p_; // '<'
        if (!name(n.name)) return fail("пустое имя тега");
        for (;;) {
            skip_ws();
            if (at_end()) return fail("обрыв файла в теге <" + n.name + ">");
            if (s_[p_] == '/') {
                if (p_ + 1 >= s_.size() || s_[p_ + 1] != '>') return fail("ожидался '/>' в <" + n.name + ">");
                p_ += 2;
                return true;
            }
            if (s_[p_] == '>') {
                ++p_;
                break;
            }
            std::string key;
            if (!name(key)) return fail("ожидалось имя атрибута в <" + n.name + ">");
            skip_ws();
            if (at_end() || s_[p_] != '=') return fail("ожидался '=' после " + key);
            ++p_;
            skip_ws();
            if (at_end() || (s_[p_] != '"' && s_[p_] != '\'')) return fail("ожидались кавычки у " + key);
            const char quote = s_[p_++];
            const std::size_t end = s_.find(quote, p_);
            if (end == std::string::npos) return fail("не закрыта кавычка у " + key);
            n.attrs.emplace_back(key, unescape(std::string_view(s_).substr(p_, end - p_)));
            p_ = end + 1;
        }

        std::string text;
        for (;;) {
            if (at_end()) return fail("не закрыт тег <" + n.name + ">");
            if (starts("<!--")) {
                if (!skip_past("-->", p_ + 4)) return fail("не закрыт комментарий");
            } else if (starts("<![CDATA[")) {
                const std::size_t end = s_.find("]]>", p_ + 9);
                if (end == std::string::npos) return fail("не закрыт CDATA");
                text.append(s_, p_ + 9, end - p_ - 9);
                p_ = end + 3;
            } else if (starts("<?")) {
                if (!skip_past("?>", p_ + 2)) return fail("не закрыт <? ?>");
            } else if (starts("</")) {
                p_ += 2;
                std::string close;
                if (!name(close)) return fail("пустое имя закрывающего тега");
                skip_ws();
                if (at_end() || s_[p_] != '>') return fail("ожидался '>' в </" + close + ">");
                ++p_;
                if (close != n.name) return fail("тег </" + close + "> закрывает <" + n.name + ">");
                break;
            } else if (s_[p_] == '<') {
                n.children.emplace_back();
                if (!element(n.children.back(), depth + 1)) return false;
            } else {
                const std::size_t next = s_.find('<', p_);
                const std::size_t stop = next == std::string::npos ? s_.size() : next;
                text += unescape(std::string_view(s_).substr(p_, stop - p_));
                p_ = stop;
            }
        }
        n.text = collapse(text);
        return true;
    }
};

// ---------------------------------------------------------------- numbers

bool to_number(std::string_view text, std::uint64_t& out) {
    int base = 10;
    std::size_t start = 0;
    if (!text.empty() && text[0] == '#') {
        base = 2;
        start = 1;
    } else if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
        base = 16;
        start = 2;
    }
    if (start >= text.size()) return false;
    std::uint64_t v = 0;
    for (std::size_t i = start; i < text.size(); ++i) {
        const int d = digit_value(text[i]);
        if (d < 0 || d >= base) return false;
        const auto ud = static_cast<std::uint64_t>(d);
        const auto ub = static_cast<std::uint64_t>(base);
        if (v > (std::numeric_limits<std::uint64_t>::max() - ud) / ub) return false;
        v = v * ub + ud;
    }
    out = v;
    return true;
}

std::uint64_t bits_mask(unsigned width) {
    return width >= 64 ? std::numeric_limits<std::uint64_t>::max() : (std::uint64_t{1} << width) - 1;
}

// ---------------------------------------------------------------- model building

// Register properties that children inherit: device, peripheral, cluster, register.
struct Props {
    std::string access;
    std::optional<std::uint64_t> size;
    std::optional<std::uint64_t> reset_value;
    std::optional<std::uint64_t> reset_mask;
};

// Reads an optional numeric child into `out`.
bool number_child(const Node& n, const char* tag, std::optional<std::uint64_t>& out, std::string& error) {
    const Node* c = n.child(tag);
    if (!c) return true;
    std::uint64_t v = 0;
    if (!to_number(c->text, v)) {
        error = "неверное число в <" + std::string(tag) + "> у «" + n.child_text("name") + "»: " + c->text;
        return false;
    }
    out = v;
    return true;
}

bool required_number(const Node& n, const char* tag, std::uint64_t& out, std::string& error) {
    std::optional<std::uint64_t> v;
    if (!number_child(n, tag, v, error)) return false;
    if (!v) {
        error = "нет <" + std::string(tag) + "> у «" + n.child_text("name") + "»";
        return false;
    }
    out = *v;
    return true;
}

bool read_props(const Node& n, const Props& parent, Props& out, std::string& error) {
    out = parent;
    const std::string access = n.child_text("access");
    if (!access.empty()) out.access = access;
    return number_child(n, "size", out.size, error) && number_child(n, "resetValue", out.reset_value, error) &&
           number_child(n, "resetMask", out.reset_mask, error);
}

// dim group of a register, cluster or peripheral. Without dim the element is one instance with index "".
struct Dim {
    bool present = false;
    std::vector<std::string> index;
    std::uint64_t increment = 0;
};

// dimIndex is "0-3" (a range), "A,B,C" (a list) or a single item.
bool dim_index_list(const std::string& text, std::uint64_t count, std::vector<std::string>& out) {
    out.clear();
    if (text.find(',') != std::string::npos) {
        std::string item;
        for (std::size_t i = 0; i <= text.size(); ++i) {
            if (i == text.size() || text[i] == ',') {
                out.push_back(collapse(item));
                item.clear();
            } else {
                item += text[i];
            }
        }
        return true;
    }
    const std::size_t dash = text.find('-');
    if (dash != std::string::npos) {
        std::uint64_t lo = 0;
        std::uint64_t hi = 0;
        if (!to_number(text.substr(0, dash), lo) || !to_number(text.substr(dash + 1), hi) || hi < lo ||
            hi - lo + 1 > kMaxDim) {
            return false;
        }
        for (std::uint64_t v = lo; v <= hi; ++v) out.push_back(std::to_string(v));
        return out.size() == count;
    }
    out.push_back(text);
    return count == 1;
}

bool read_dim(const Node& n, Dim& d, std::string& error) {
    d = Dim();
    d.index.push_back(std::string());
    if (!n.child("dim")) return true;
    d.present = true;
    std::uint64_t count = 0;
    if (!required_number(n, "dim", count, error) || !required_number(n, "dimIncrement", d.increment, error)) return false;
    if (count == 0 || count > kMaxDim) {
        error = "неверный dim у «" + n.child_text("name") + "»: " + std::to_string(count);
        return false;
    }
    const Node* idx = n.child("dimIndex");
    if (idx) {
        if (!dim_index_list(idx->text, count, d.index)) {
            error = "неверный dimIndex у «" + n.child_text("name") + "»: " + idx->text;
            return false;
        }
    } else {
        d.index.clear();
        for (std::uint64_t i = 0; i < count; ++i) d.index.push_back(std::to_string(i));
    }
    if (d.index.size() != count) {
        error = "dimIndex не совпадает с dim у «" + n.child_text("name") + "»";
        return false;
    }
    return true;
}

// Replaces every %s in the name with the index of the array element.
std::string expand_name(std::string name, const std::string& index, bool present) {
    if (!present) return name;
    for (std::size_t p = name.find("%s"); p != std::string::npos; p = name.find("%s", p + index.size())) {
        name.replace(p, 2, index);
    }
    return name;
}

// bitRange is "[msb:lsb]".
bool bit_range(const std::string& text, std::uint64_t& msb, std::uint64_t& lsb) {
    if (text.size() < 5 || text.front() != '[' || text.back() != ']') return false;
    const std::size_t colon = text.find(':');
    if (colon == std::string::npos) return false;
    return to_number(text.substr(1, colon - 1), msb) && to_number(text.substr(colon + 1, text.size() - colon - 2), lsb);
}

bool read_field(const Node& n, const std::string& access, unsigned size, Field& f, std::string& error) {
    f.name = n.child_text("name");
    if (f.name.empty()) {
        error = "поле без имени";
        return false;
    }
    f.description = n.child_text("description");
    const std::string own = n.child_text("access");
    f.access = own.empty() ? access : own;

    std::uint64_t lsb = 0;
    std::uint64_t width = 0;
    if (const Node* range = n.child("bitRange")) {
        std::uint64_t msb = 0;
        if (!bit_range(range->text, msb, lsb) || msb < lsb) {
            error = "неверный bitRange у поля «" + f.name + "»: " + range->text;
            return false;
        }
        width = msb - lsb + 1;
    } else if (n.child("bitOffset") && n.child("bitWidth")) {
        if (!required_number(n, "bitOffset", lsb, error) || !required_number(n, "bitWidth", width, error)) return false;
    } else if (n.child("lsb") && n.child("msb")) {
        std::uint64_t msb = 0;
        if (!required_number(n, "lsb", lsb, error) || !required_number(n, "msb", msb, error)) return false;
        if (msb < lsb) {
            error = "msb меньше lsb у поля «" + f.name + "»";
            return false;
        }
        width = msb - lsb + 1;
    } else {
        error = "у поля «" + f.name + "» нет положения бит";
        return false;
    }
    if (width == 0 || lsb + width > size) {
        error = "поле «" + f.name + "» выходит за регистр размером " + std::to_string(size) + " бит";
        return false;
    }
    f.lsb = static_cast<unsigned>(lsb);
    f.width = static_cast<unsigned>(width);
    f.mask = bits_mask(f.width) << f.lsb;
    return true;
}

bool add_items(const Node& parent, const Props& props, const std::string& cluster, std::uint64_t offset,
               std::vector<Register>& out, std::string& error);

bool add_register(const Node& n, const Props& parent, const std::string& cluster, std::uint64_t offset,
                  std::vector<Register>& out, std::string& error) {
    Props p;
    if (!read_props(n, parent, p, error)) return false;
    Dim dim;
    if (!read_dim(n, dim, error)) return false;
    std::uint64_t address_offset = 0;
    if (!required_number(n, "addressOffset", address_offset, error)) return false;

    const std::string name = n.child_text("name");
    if (name.empty()) {
        error = "регистр без имени";
        return false;
    }
    const std::uint64_t size = p.size.value_or(32);
    if (size != 8 && size != 16 && size != 32 && size != 64) {
        error = "неверный size у регистра «" + name + "»: " + std::to_string(size);
        return false;
    }

    std::vector<Field> fields;
    if (const Node* list = n.child("fields")) {
        for (const Node& fn : list->children) {
            if (fn.name != "field") continue;
            Field f;
            if (!read_field(fn, p.access, static_cast<unsigned>(size), f, error)) return false;
            fields.push_back(f);
        }
    }

    for (std::size_t i = 0; i < dim.index.size(); ++i) {
        Register r;
        r.name = expand_name(name, dim.index[i], dim.present);
        r.cluster = cluster;
        r.description = n.child_text("description");
        r.access = p.access;
        r.offset = offset + address_offset + static_cast<std::uint64_t>(i) * dim.increment;
        r.size = static_cast<unsigned>(size);
        r.reset_value = p.reset_value.value_or(0);
        r.reset_mask = p.reset_mask.value_or(bits_mask(r.size));
        r.fields = fields;
        out.push_back(std::move(r));
    }
    return true;
}

bool add_cluster(const Node& n, const Props& parent, const std::string& cluster, std::uint64_t offset,
                 std::vector<Register>& out, std::string& error) {
    Props p;
    if (!read_props(n, parent, p, error)) return false;
    Dim dim;
    if (!read_dim(n, dim, error)) return false;
    std::uint64_t address_offset = 0;
    if (!required_number(n, "addressOffset", address_offset, error)) return false;
    const std::string name = n.child_text("name");
    if (name.empty()) {
        error = "кластер без имени";
        return false;
    }
    for (std::size_t i = 0; i < dim.index.size(); ++i) {
        const std::string inst = expand_name(name, dim.index[i], dim.present);
        const std::string path = cluster.empty() ? inst : cluster + "." + inst;
        const std::uint64_t base = offset + address_offset + static_cast<std::uint64_t>(i) * dim.increment;
        if (!add_items(n, p, path, base, out, error)) return false;
    }
    return true;
}

bool add_items(const Node& parent, const Props& props, const std::string& cluster, std::uint64_t offset,
               std::vector<Register>& out, std::string& error) {
    for (const Node& c : parent.children) {
        if (c.name == "register") {
            if (!add_register(c, props, cluster, offset, out, error)) return false;
        } else if (c.name == "cluster") {
            if (!add_cluster(c, props, cluster, offset, out, error)) return false;
        }
    }
    return true;
}

// One peripheral element of the file, resolved on demand because derivedFrom may name a later one.
struct Entry {
    const Node* node = nullptr;
    std::string name;
    int state = 0; // 0: not yet, 1: in progress, 2: done
    Props props;
    Peripheral per;
};

bool same_register(const Register& a, const Register& b) {
    return a.name == b.name && a.cluster == b.cluster;
}

bool resolve(std::vector<Entry>& es, std::size_t i, const Props& device, std::string& error) {
    if (es[i].state == 2) return true;
    if (es[i].state == 1) {
        error = "цикл derivedFrom у периферии " + es[i].name;
        return false;
    }
    es[i].state = 1;
    const Node& n = *es[i].node;
    Peripheral& p = es[i].per;
    p.name = es[i].name;
    if (p.name.empty()) {
        error = "периферия без имени";
        return false;
    }
    if (n.child("dim")) {
        error = "периферия с dim не поддерживается: " + p.name;
        return false;
    }

    Props base_props = device;
    std::vector<Register> base_registers;
    const std::string derived = n.attr("derivedFrom");
    if (!derived.empty()) {
        const auto it = std::find_if(es.begin(), es.end(), [&](const Entry& e) { return e.name == derived; });
        if (it == es.end()) {
            error = "derivedFrom ссылается на отсутствующую периферию " + derived + " (у " + p.name + ")";
            return false;
        }
        const auto j = static_cast<std::size_t>(it - es.begin());
        if (!resolve(es, j, device, error)) return false;
        const Peripheral& base = es[j].per;
        base_props = es[j].props;
        base_registers = base.registers;
        p.derived_from = derived;
        p.description = base.description;
        p.group = base.group;
        p.base = base.base;
    }

    if (!read_props(n, base_props, es[i].props, error)) return false;
    const std::string description = n.child_text("description");
    if (!description.empty()) p.description = description;
    const std::string group = n.child_text("groupName");
    if (!group.empty()) p.group = group;
    if (n.child("baseAddress")) {
        if (!required_number(n, "baseAddress", p.base, error)) return false;
    } else if (derived.empty()) {
        error = "нет baseAddress у периферии " + p.name;
        return false;
    }

    std::vector<Register> own;
    if (const Node* regs = n.child("registers")) {
        if (!add_items(*regs, es[i].props, std::string(), 0, own, error)) return false;
    }
    p.registers = std::move(base_registers);
    for (Register& r : own) {
        const auto it = std::find_if(p.registers.begin(), p.registers.end(),
                                     [&](const Register& old) { return same_register(old, r); });
        if (it != p.registers.end()) {
            *it = std::move(r);
        } else {
            p.registers.push_back(std::move(r));
        }
    }
    for (Register& r : p.registers) r.address = p.base + r.offset;
    es[i].state = 2;
    return true;
}

bool build(const Node& root, Device& out, std::string& error) {
    if (root.name != "device") {
        error = "корень файла не <device>, а <" + root.name + ">";
        return false;
    }
    out.name = root.child_text("name");
    out.vendor = root.child_text("vendor");

    Props device;
    if (!read_props(root, Props(), device, error)) return false;

    const Node* periphs = root.child("peripherals");
    if (!periphs) {
        error = "в файле нет <peripherals>";
        return false;
    }
    std::vector<Entry> es;
    for (const Node& c : periphs->children) {
        if (c.name != "peripheral") continue;
        Entry e;
        e.node = &c;
        e.name = c.child_text("name");
        es.push_back(std::move(e));
    }
    for (std::size_t i = 0; i < es.size(); ++i) {
        if (!resolve(es, i, device, error)) return false;
    }
    for (Entry& e : es) out.peripherals.push_back(std::move(e.per));
    return true;
}

} // namespace

const Peripheral* Device::find(const std::string& peripheral) const {
    for (const Peripheral& p : peripherals) {
        if (p.name == peripheral) return &p;
    }
    return nullptr;
}

bool parse(const std::string& xml, Device& out, std::string& error) {
    Node root;
    XmlParser parser(xml);
    out = Device();
    return parser.parse(root, error) && build(root, out, error);
}

bool load(const std::string& path, Device& out, std::string& error) {
    std::ifstream in(fs::u8path(path), std::ios::binary);
    if (!in) {
        error = "нет файла: " + path;
        return false;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    if (!parse(ss.str(), out, error)) {
        error = path + ": " + error;
        return false;
    }
    return true;
}

std::string find_file(const target::Target& t, const std::string& sdk_root) {
    if (t.svd.empty()) return {};
    const fs::path rel = fs::u8path(t.svd);
    std::error_code ec;
    if (rel.is_absolute()) return fs::is_regular_file(rel, ec) ? rel.u8string() : std::string();
    if (sdk_root.empty()) return {};
    fs::path dir = fs::u8path(sdk_root);
    for (int up = 0; up <= kMaxUp; ++up) {
        const fs::path candidate = dir / rel;
        if (fs::is_regular_file(candidate, ec)) return candidate.u8string();
        const fs::path parent = dir.parent_path();
        if (parent.empty() || parent == dir) break;
        dir = parent;
    }
    return {};
}

bool load_for_target(const target::Target& t, const std::string& sdk_root, Device& out, std::string& error) {
    if (t.svd.empty()) {
        error = "у цели " + t.name + " не задан svd";
        return false;
    }
    const std::string path = find_file(t, sdk_root);
    if (path.empty()) {
        error = "SVD " + t.svd + " не найден в SDK " + sdk_root;
        return false;
    }
    return load(path, out, error);
}

std::vector<FieldValue> decode(std::uint64_t value, const Register& reg) {
    std::vector<FieldValue> out;
    value &= bits_mask(reg.size);
    out.reserve(reg.fields.size());
    for (const Field& f : reg.fields) {
        FieldValue v;
        v.name = f.name;
        v.description = f.description;
        v.access = f.access;
        v.lsb = f.lsb;
        v.width = f.width;
        v.value = (value & f.mask) >> f.lsb;
        out.push_back(std::move(v));
    }
    return out;
}

} // namespace svd
