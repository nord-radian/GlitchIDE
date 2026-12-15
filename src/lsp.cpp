#include "lsp.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <limits>
#include <thread>

namespace lsp {

namespace {

const json::Value* field(const json::Value& v, const char* name) { return v.find(name); }

int number(const json::Value& v, const char* name, int fallback = 0) {
    const json::Value* n = field(v, name);
    if (!n || n->type != json::Value::Type::Number || !(n->number >= 0)
        || n->number > std::numeric_limits<int>::max()) return fallback;
    const auto value = static_cast<int>(n->number);
    return value == n->number ? value : fallback;
}

bool read_range(const json::Value& range, Position& start, Position& end) {
    auto read = [](const json::Value* pos, Position& where) {
        if (!pos) return false;
        where = {number(*pos, "line", -1), number(*pos, "character", -1)};
        return where.line >= 0 && where.column >= 0;
    };
    return read(range.find("start"), start) && read(range.find("end"), end)
        && (start.line < end.line || (start.line == end.line && start.column <= end.column));
}

const json::Value* start_of_range(const json::Value& v) {
    const json::Value* range = field(v, "range");
    if (!range) range = field(v, "targetRange");
    return range ? field(*range, "start") : nullptr;
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string contents_text(const json::Value& contents) {
    if (contents.type == json::Value::Type::String) return contents.string;
    if (contents.type == json::Value::Type::Object) {
        const json::Value* value = field(contents, "value");
        return value && value->type == json::Value::Type::String ? value->string : std::string();
    }
    if (contents.type == json::Value::Type::Array) {
        std::string out;
        for (const json::Value& item : contents.items) {
            const std::string text = contents_text(item);
            if (text.empty()) continue;
            if (!out.empty()) out += '\n';
            out += text;
        }
        return out;
    }
    return {};
}

} // namespace

std::string quote(const std::string& text) {
    std::string out = "\"";
    for (const char c : text) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    static const char* const hex = "0123456789abcdef";
                    out += "\\u00";
                    out += hex[(static_cast<unsigned char>(c) >> 4) & 0xF];
                    out += hex[static_cast<unsigned char>(c) & 0xF];
                } else {
                    out += c;
                }
        }
    }
    out += '"';
    return out;
}

std::string uri_for_path(const std::string& path) {
    std::string abs = path;
#ifdef _WIN32
    std::replace(abs.begin(), abs.end(), '\\', '/');
#endif
    if (abs.empty() || abs[0] != '/') {
        // A relative path is resolved by the caller; keep it stable anyway.
        if (!abs.empty() && abs[0] != '/') abs = "/" + abs;
    }
    static const char* const hex = "0123456789ABCDEF";
    std::string out = "file://";
    for (const unsigned char c : abs) {
        if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 0xF];
        }
    }
    return out;
}

std::string path_for_uri(const std::string& uri) {
    std::string rest = uri;
    const std::string prefix = "file://";
    if (rest.rfind(prefix, 0) == 0) rest = rest.substr(prefix.size());

    std::string out;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (rest[i] == '%' && i + 2 < rest.size()) {
            const std::string digits = rest.substr(i + 1, 2);
            char* end = nullptr;
            const long value = std::strtol(digits.c_str(), &end, 16);
            if (end && *end == '\0') {
                out += static_cast<char>(value);
                i += 2;
                continue;
            }
        }
        out += rest[i];
    }
    // Decode %3A before checking for a Windows drive prefix.
    if (out.size() > 3 && out[0] == '/' && out[2] == ':' && out[3] == '/') out.erase(0, 1);
    return out;
}

std::string frame(const std::string& payload) {
    return "Content-Length: " + std::to_string(payload.size()) + "\r\n\r\n" + payload;
}

void extract(std::string& buffer, std::vector<std::string>& payloads) {
    while (true) {
        const std::size_t crlf = buffer.find("\r\n\r\n");
        const std::size_t lf = buffer.find("\n\n");
        std::size_t end = std::string::npos;
        std::size_t sep = 0;
        if (crlf != std::string::npos) {
            end = crlf;
            sep = 4;
        }
        if (lf != std::string::npos && (end == std::string::npos || lf < end)) {
            end = lf;
            sep = 2;
        }
        if (end == std::string::npos) return;
        const std::string header = buffer.substr(0, end);
        std::size_t length = std::string::npos;
        std::size_t pos = 0;
        while (pos <= header.size()) {
            std::size_t nl = header.find('\n', pos);
            if (nl == std::string::npos) nl = header.size();
            std::string line = header.substr(pos, nl - pos);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const std::string key = lower(line.substr(0, line.find(':')));
            if (key == "content-length") {
                const std::string value = line.substr(line.find(':') + 1);
                length = static_cast<std::size_t>(std::strtoul(value.c_str(), nullptr, 10));
            }
            pos = nl + 1;
        }
        if (length == std::string::npos) {
            // Broken header: drop it, keep the rest.
            buffer.erase(0, end + sep);
            continue;
        }
        if (buffer.size() < end + sep + length) return;
        payloads.push_back(buffer.substr(end + sep, length));
        buffer.erase(0, end + sep + length);
    }
}

bool parse_message(const std::string& payload, Message& out, std::string& error) {
    out = Message{};
    json::Value v;
    if (!json::parse(payload, v, error)) return false;
    if (v.type != json::Value::Type::Object) {
        error = "сообщение LSP не объект JSON";
        return false;
    }
    if (const json::Value* id = field(v, "id")) {
        out.has_id = true;
        if (id->type == json::Value::Type::Number) out.id = static_cast<long long>(id->number);
        else if (id->type == json::Value::Type::String) out.id = std::strtoll(id->string.c_str(), nullptr, 10);
    }
    if (const json::Value* method = field(v, "method")) {
        if (method->type == json::Value::Type::String) out.method = method->string;
    }
    if (const json::Value* params = field(v, "params")) out.params = *params;
    if (const json::Value* result = field(v, "result")) out.result = *result;
    if (const json::Value* err = field(v, "error")) {
        out.error = *err;
        out.has_error = true;
    }
    return true;
}

std::string position_params(const std::string& path, int line, int column) {
    return "{\"textDocument\":{\"uri\":" + quote(uri_for_path(path)) + "},\"position\":{\"line\":"
        + std::to_string(line) + ",\"character\":" + std::to_string(column) + "}}";
}

std::vector<Diagnostic> diagnostics_from(const json::Value& params) {
    std::vector<Diagnostic> out;
    if (params.type != json::Value::Type::Object) return out;
    const json::Value* uri = field(params, "uri");
    const json::Value* list = field(params, "diagnostics");
    if (!uri || !list || list->type != json::Value::Type::Array) return out;
    for (const json::Value& d : list->items) {
        const json::Value* start = start_of_range(d);
        Diagnostic diag;
        diag.file = path_for_uri(uri->string);
        diag.line = start ? number(*start, "line") : 0;
        diag.column = start ? number(*start, "character") : 0;
        diag.severity = number(d, "severity", 1);
        diag.message = d.text("message");
        diag.source = d.text("source");
        if (const auto* actions = d.find("codeActions")) {
            for (const auto& action : actions->items) {
                const auto* edit = action.find("edit");
                Fix fix;
                fix.title = action.text("title");
                if (edit && !action.find("command") && changes_from(*edit, fix.changes))
                    diag.fixes.push_back(std::move(fix));
            }
        }
        out.push_back(std::move(diag));
    }
    return out;
}

std::vector<Completion> completions_from(const json::Value& result) {
    std::vector<Completion> out;
    const json::Value* items = &result;
    if (result.type == json::Value::Type::Object) items = field(result, "items");
    if (!items || items->type != json::Value::Type::Array) return out;
    for (const json::Value& item : items->items) {
        if (item.type != json::Value::Type::Object) continue;
        Completion c;
        c.label = item.text("label");
        c.detail = item.text("detail");
        c.kind = number(item, "kind", 1);
        c.insert = item.text("insertText");
        if (const json::Value* edit = field(item, "textEdit")) {
            const auto* range = edit->find("range");
            if (!range) range = edit->find("replace");
            if (range && !read_range(*range, c.start, c.end)) continue;
            const json::Value* text = field(*edit, "newText");
            if (text && text->type == json::Value::Type::String) c.insert = text->string;
        }
        if (c.insert.empty()) c.insert = c.label;
        // Snippet syntax is not offered in our capabilities; drop markers defensively.
        if (number(item, "insertTextFormat", 1) == 2) {
            std::string plain;
            for (std::size_t i = 0; i < c.insert.size(); ++i) {
                if (c.insert[i] == '$' && i + 1 < c.insert.size()) {
                    if (c.insert[i + 1] == '{') {
                        const std::size_t close = c.insert.find('}', i + 2);
                        const std::size_t colon = c.insert.find(':', i + 2);
                        if (close != std::string::npos) {
                            if (colon != std::string::npos && colon < close) plain += c.insert.substr(colon + 1, close - colon - 1);
                            i = close;
                            continue;
                        }
                    } else if (std::isdigit(static_cast<unsigned char>(c.insert[i + 1]))) {
                        ++i;
                        continue;
                    }
                }
                plain += c.insert[i];
            }
            c.insert = plain;
        }
        if (!c.label.empty()) out.push_back(std::move(c));
    }
    return out;
}

std::vector<Location> locations_from(const json::Value& result) {
    std::vector<Location> out;
    auto add = [&out](const json::Value& v) {
        if (v.type != json::Value::Type::Object) return;
        const json::Value* uri = field(v, "uri");
        if (!uri) uri = field(v, "targetUri");
        if (!uri || uri->type != json::Value::Type::String) return;
        const json::Value* start = start_of_range(v);
        Location loc;
        loc.file = path_for_uri(uri->string);
        loc.line = start ? number(*start, "line") : 0;
        loc.column = start ? number(*start, "character") : 0;
        out.push_back(std::move(loc));
    };
    if (result.type == json::Value::Type::Array) {
        for (const json::Value& item : result.items) add(item);
    } else {
        add(result);
    }
    return out;
}

std::string hover_from(const json::Value& result) {
    if (result.type != json::Value::Type::Object) return {};
    const json::Value* contents = field(result, "contents");
    return contents ? contents_text(*contents) : std::string();
}

std::string signature_from(const json::Value& result) {
    const auto* list = result.find("signatures");
    if (!list || list->items.empty()) return {};
    const std::size_t active = number(result, "activeSignature");
    const auto& sig = list->items[active < list->items.size() ? active : 0];
    std::string text = sig.text("label");
    const auto* params = sig.find("parameters");
    const std::size_t arg = number(sig, "activeParameter", number(result, "activeParameter"));
    if (params && arg < params->items.size()) {
        text += "\nАргумент " + std::to_string(arg + 1);
        const auto label = params->items[arg].text("label");
        if (!label.empty()) text += " — " + label;
    }
    return text;
}

bool edits_from(const json::Value& array, std::vector<Edit>& out) {
    if (array.type != json::Value::Type::Array) return false;
    std::vector<Edit> parsed;
    for (const auto& item : array.items) {
        const auto* range = item.find("range");
        const auto* text = item.find("newText");
        Edit edit;
        if (!range || !read_range(*range, edit.start, edit.end)
            || !text || text->type != json::Value::Type::String) return false;
        edit.text = text->string;
        parsed.push_back(std::move(edit));
    }
    out = std::move(parsed);
    return true;
}

bool changes_from(const json::Value& workspace_edit, Changes& out) {
    const auto* changes = workspace_edit.find("changes");
    if (!changes || changes->type != json::Value::Type::Object || workspace_edit.find("documentChanges"))
        return false;
    Changes parsed;
    for (std::size_t i = 0; i < changes->keys.size(); ++i) {
        const auto& uri = changes->keys[i];
        if (uri.rfind("file:///", 0) != 0) return false;
        const auto file = path_for_uri(uri);
        if (file.find('\0') != std::string::npos || parsed.count(file)) return false;
        if (!edits_from(changes->items[i], parsed[file])) return false;
    }
    out = std::move(parsed);
    return true;
}

bool apply_edits(const std::string& source, const std::vector<Edit>& edits, std::string& result) {
    std::vector<std::size_t> lines{0};
    for (std::size_t i = 0; i < source.size(); ++i)
        if (source[i] == '\n') lines.push_back(i + 1);
    auto offset = [&](Position p, std::size_t& pos) {
        if (p.line < 0 || p.column < 0 || std::size_t(p.line) >= lines.size()) return false;
        const auto line = std::size_t(p.line);
        const auto end = line + 1 < lines.size() ? lines[line + 1] - 1 : source.size();
        if (std::size_t(p.column) > end - lines[line]) return false;
        pos = lines[line] + p.column;
        return pos == end || (static_cast<unsigned char>(source[pos]) & 0xc0) != 0x80;
    };
    struct Span { std::size_t start, end; const std::string* text; };
    std::vector<Span> spans;
    for (const Edit& edit : edits) {
        Span span{0, 0, &edit.text};
        if (!offset(edit.start, span.start) || !offset(edit.end, span.end) || span.start > span.end)
            return false;
        spans.push_back(span);
    }
    std::stable_sort(spans.begin(), spans.end(), [](const Span& a, const Span& b) {
        return a.start < b.start;
    });
    std::string text;
    text.reserve(source.size());
    std::size_t at = 0;
    for (const auto& span : spans) {
        if (span.start < at) return false;
        text.append(source, at, span.start - at);
        text += *span.text;
        at = span.end;
    }
    text.append(source, at, std::string::npos);
    result = std::move(text);
    return true;
}

bool Client::start(const std::string& program, const std::string& root, const std::string& compile_db_dir,
                   std::string& error, int timeout_ms) {
    stop();
    // Older clangd versions lack positionEncodings. Keep their byte columns
    // consistent with the editor as well.
    std::vector<std::string> argv = {program, "--background-index", "--log=error", "--offset-encoding=utf-8"};
    if (!compile_db_dir.empty()) argv.push_back("--compile-commands-dir=" + compile_db_dir);
    if (!child_.start(argv, root, true)) {
        error = child_.error();
        return false;
    }
    const std::string root_uri = uri_for_path(root);
    std::string params = "{\"processId\":null,\"rootPath\":" + quote(root) + ",\"rootUri\":" + quote(root_uri)
        + R"(,"capabilities":{"general":{"positionEncodings":["utf-8"]},"textDocument":{)"
          R"("completion":{"completionItem":{"snippetSupport":false}},)"
          R"("hover":{"contentFormat":["plaintext","markdown"]},)"
          R"("codeAction":{"codeActionLiteralSupport":{"codeActionKind":{"valueSet":["quickfix"]}}},)"
          R"("publishDiagnostics":{"codeActionsInline":true,"versionSupport":true},)"
          R"("signatureHelp":{},"definition":{},"references":{},"formatting":{},"rename":{}}}})";
    const long long id = request("initialize", params);
    Message response;
    if (!wait(id, response, timeout_ms) || response.has_error) {
        error = "clangd не ответил на initialize";
        stop();
        return false;
    }
    if (!notify("initialized", "{}")) {
        error = "clangd не принял initialized";
        stop();
        return false;
    }
    ready_ = true;
    return true;
}

void Client::stop() {
    ready_ = false;
    child_.stop();
    buffer_.clear();
}

bool Client::running() {
    return ready_ && child_.running();
}

long long Client::request(const std::string& method, const std::string& params_json) {
    const long long id = next_id_++;
    const std::string payload = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) + ",\"method\":" + quote(method)
        + ",\"params\":" + params_json + "}";
    child_.write_line("Content-Length: " + std::to_string(payload.size()) + "\r");
    child_.write_line("\r");
    child_.write_line(payload);
    return id;
}

bool Client::notify(const std::string& method, const std::string& params_json) {
    const std::string payload =
        "{\"jsonrpc\":\"2.0\",\"method\":" + quote(method) + ",\"params\":" + params_json + "}";
    return child_.write_line("Content-Length: " + std::to_string(payload.size()) + "\r")
        && child_.write_line("\r") && child_.write_line(payload);
}

void Client::poll(std::vector<Message>& out) {
    buffer_ += child_.take_output();
    std::vector<std::string> payloads;
    extract(buffer_, payloads);
    for (const std::string& payload : payloads) {
        Message message;
        std::string error;
        if (parse_message(payload, message, error)) out.push_back(std::move(message));
    }
}

bool Client::wait(long long id, Message& out, int timeout_ms) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        std::vector<Message> messages;
        poll(messages);
        for (Message& m : messages) {
            if (m.has_id && m.id == id) {
                out = std::move(m);
                return true;
            }
        }
        if (!child_.running()) {
            // One last read: the answer may have arrived before the exit.
            poll(messages);
            for (Message& m : messages) {
                if (m.has_id && m.id == id) {
                    out = std::move(m);
                    return true;
                }
            }
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

void Client::did_open(const std::string& path, const std::string& text, const std::string& language_id) {
    notify("textDocument/didOpen", "{\"textDocument\":{\"uri\":" + quote(uri_for_path(path))
        + ",\"languageId\":" + quote(language_id) + ",\"version\":1,\"text\":" + quote(text) + "}}");
}

void Client::did_change(const std::string& path, const std::string& text, int version) {
    notify("textDocument/didChange", "{\"textDocument\":{\"uri\":" + quote(uri_for_path(path))
        + ",\"version\":" + std::to_string(version) + "},\"contentChanges\":[{\"text\":" + quote(text) + "}]}");
}

void Client::did_close(const std::string& path) {
    notify("textDocument/didClose", "{\"textDocument\":{\"uri\":" + quote(uri_for_path(path)) + "}}");
}

} // namespace lsp
