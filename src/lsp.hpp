#pragma once

#include <map>
#include <string>
#include <vector>

#include "json.hpp"
#include "proc.hpp"

// A Language Server Protocol client: JSON-RPC over stdio with Content-Length
// framing. The editor talks to clangd through it; the message parsing is
// independent of the process and is covered by tests with real clangd replies.
namespace lsp {

struct Location {
    std::string file;
    int line = 0;   // 0-based, as LSP sends it
    int column = 0; // 0-based, UTF-8 byte offsets, matching the editor
};

struct Position {
    int line = -1;
    int column = -1;
};

struct Edit {
    Position start, end;
    std::string text;
};

using Changes = std::map<std::string, std::vector<Edit>>;

struct Fix {
    std::string title;
    Changes changes;
};

struct Diagnostic {
    std::string file;
    int line = 0;
    int column = 0;
    int severity = 1; // 1 error, 2 warning, 3 information, 4 hint
    std::string message;
    std::string source;
    std::vector<Fix> fixes;
};

struct Completion {
    std::string label;
    std::string detail;
    std::string insert; // text put into the buffer
    int kind = 1;
    Position start, end;
};

// One decoded JSON-RPC message: a response (has_id, no method), a notification
// (method, no id) or a server request (both).
struct Message {
    bool has_id = false;
    long long id = 0;
    std::string method;
    json::Value params;
    json::Value result;
    json::Value error;
    bool has_error = false;

    bool is_response() const { return has_id && method.empty(); }
    bool is_notification() const { return !has_id && !method.empty(); }
};

std::string uri_for_path(const std::string& path);
std::string path_for_uri(const std::string& uri);

// Quotes a string as a JSON string literal.
std::string quote(const std::string& text);

// Frames a JSON payload as an LSP message: Content-Length header, blank line, body.
std::string frame(const std::string& payload);

// Pulls complete messages out of a byte stream; the incomplete tail stays in `buffer`.
void extract(std::string& buffer, std::vector<std::string>& payloads);

bool parse_message(const std::string& payload, Message& out, std::string& error);

// Params of textDocument/completion, hover, definition and references.
std::string position_params(const std::string& path, int line, int column);

std::vector<Diagnostic> diagnostics_from(const json::Value& params);
std::vector<Completion> completions_from(const json::Value& result);
std::vector<Location> locations_from(const json::Value& result);
std::string hover_from(const json::Value& result);
std::string signature_from(const json::Value& result);
// Decode only text edits. Resource operations cannot be applied to an editor buffer.
bool edits_from(const json::Value& array, std::vector<Edit>& out);
bool changes_from(const json::Value& workspace_edit, Changes& out);
// Positions all refer to the unmodified snapshot. Reject overlapping and invalid edits.
bool apply_edits(const std::string& source, const std::vector<Edit>& edits, std::string& result);

// A language server process. Requests are asynchronous: the caller keeps the
// id and reads the response through poll() or wait().
class Client {
public:
    ~Client() { stop(); }
    Client() = default;
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    // Starts the server, performs initialize/initialized. `compile_db_dir`
    // may be empty. Returns false with a reason in `error`.
    bool start(const std::string& program, const std::string& root, const std::string& compile_db_dir,
               std::string& error, int timeout_ms = 5000);
    void stop();
    bool running();

    long long request(const std::string& method, const std::string& params_json);
    bool notify(const std::string& method, const std::string& params_json);

    // Reads the server output: notifications and responses that arrived so far.
    void poll(std::vector<Message>& out);
    // Waits for the response with `id`; other messages read meanwhile are dropped.
    bool wait(long long id, Message& out, int timeout_ms);

    void did_open(const std::string& path, const std::string& text, const std::string& language_id);
    void did_change(const std::string& path, const std::string& text, int version);
    void did_close(const std::string& path);

private:
    proc::Child child_;
    std::string buffer_;
    long long next_id_ = 1;
    bool ready_ = false;
};

} // namespace lsp
