#include "lsp.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>

namespace {
namespace fs = std::filesystem;
int failures = 0;
void check(bool passed, const char* message) {
    std::printf("%s %s\n", passed ? "ok" : "FAIL", message);
    if (!passed) ++failures;
}

void edit_tests() {
    std::string out;
    const std::string text = u8"/*я*/ foo\nfoo";
    const std::vector<lsp::Edit> changes{{{1, 0}, {1, 3}, "new"}, {{0, 7}, {0, 10}, "new"}};
    check(lsp::apply_edits(text, changes, out) && out == u8"/*я*/ new\nnew", "unsorted edits use original UTF-8 bytes");
    check(!lsp::apply_edits(text, {{{0, 3}, {1, 0}, "x"}}, out), "reject split UTF-8 sequence");
    check(!lsp::apply_edits(text, {{{0, 7}, {1, 2}, "x"}, {{1, 1}, {1, 2}, "y"}}, out), "reject overlap");
    check(!lsp::apply_edits(text, {{{0, 0}, {0, 11}, "x"}}, out), "reject column beyond line");
    check(out == u8"/*я*/ new\nnew", "failed edits do not change output");
    check(lsp::apply_edits("a\nb", {{{0, 1}, {1, 0}, " + "}}, out) && out == "a + b", "join lines");
    check(lsp::apply_edits("", {{{0, 0}, {0, 0}, "a"}, {{0, 0}, {0, 0}, "b"}}, out)
          && out == "ab", "insertions at same offset keep order");
    lsp::Message response;
    std::string error;
    lsp::Changes targets;
    check(lsp::parse_message(R"({"result":{"changes":{"file:///tmp/x":[],"file:///tmp/y":[]}}})", response, error)
          && lsp::changes_from(response.result, targets) && targets.size() == 2, "multi-file workspace edit");
    check(lsp::parse_message(R"({"result":{"documentChanges":[{"kind":"delete"}]}})", response, error)
          && !lsp::changes_from(response.result, targets), "reject resource operations");
    check(lsp::path_for_uri(lsp::uri_for_path(u8"C:/Мой проект/файл.c")) == u8"C:/Мой проект/файл.c",
          "Windows UTF-8 URI round trip");
}

void live_tests(const char* program) {
    const auto id = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto dir = fs::temp_directory_path() / ("glitch-lsp-" + std::to_string(id));
    if (!fs::create_directory(dir)) { check(false, "temporary directory"); return; }
    const auto path = (dir / "main.c").generic_u8string();
    const std::string source = u8"int myVariable;\nint fn(int one,int two){return one;}\n"
                               u8"int main(void){ /*ж🔥*/ myVariablf = 2; return fn(1,2);}\n";
    std::ofstream(fs::u8path(path), std::ios::binary) << source;
    std::string error;
    lsp::Client client;
    const bool ready = client.start(program, dir.generic_u8string(), "", error);
    check(ready, "live clangd initialize");
    if (ready) {
        client.did_open(path, source, "c");
        auto col = [&](const char* marker) {
            const auto start = source.find("int main");
            return int(source.find(marker, start) - start);
        };
        auto params = [&](const char* marker) { return lsp::position_params(path, 2, col(marker)); };
        auto ask = [&](const std::string& method, const std::string& args) {
            const auto request = client.request("textDocument/" + method, args);
            lsp::Message message;
            check(client.wait(request, message, 3000) && !message.has_error, method.c_str());
            return message.result;
        };
        std::vector<lsp::Diagnostic> diags;
        for (int i = 0; i < 250 && diags.empty(); ++i) {
            std::vector<lsp::Message> messages;
            client.poll(messages);
            for (const auto& m : messages) {
                if (m.method == "textDocument/publishDiagnostics") diags = lsp::diagnostics_from(m.params);
            }
            if (diags.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        check(!diags.empty() && diags[0].column == col("myV") && !diags[0].fixes.empty(), "inline fix after Unicode");
        const auto definition = lsp::locations_from(ask("definition", params("fn")));
        check(!definition.empty() && definition[0].line == 1 && definition[0].column == 4, "definition after Unicode");
        check(lsp::signature_from(ask("signatureHelp", params("2);"))).find("Аргумент 2") != std::string::npos,
              "signature active parameter");
        auto base = params("fn");
        base.pop_back();
        check(lsp::locations_from(ask("references", base + R"(,"context":{"includeDeclaration":true}})")).size() >= 2,
              "find declarations and references");
        lsp::Changes changes;
        std::string result;
        check(lsp::changes_from(ask("rename", base + R"(,"newName":"renamed"})"), changes)
              && changes.size() == 1 && lsp::apply_edits(source, changes.begin()->second, result)
              && result.find("int renamed") != std::string::npos && result.find("return renamed") != std::string::npos,
              "rename declaration and use");
        std::vector<lsp::Edit> format;
        const auto options = R"({"textDocument":{"uri":)" + lsp::quote(lsp::uri_for_path(path))
                             + R"(},"options":{"tabSize":4,"insertSpaces":true}})";
        check(lsp::edits_from(ask("formatting", options), format) && !format.empty()
              && lsp::apply_edits(source, format, result) && result.find(", int two") != std::string::npos,
              "clang-format text edits");
        std::string updated = source;
        updated.replace(updated.find("myVariablf"), 10, "myVari");
        client.did_change(path, updated, 2);
        const auto suggestions = lsp::completions_from(ask("completion", lsp::position_params(path, 2, col("myV") + 6)));
        check(std::any_of(suggestions.begin(), suggestions.end(), [&](const lsp::Completion& item) {
            return item.insert == "myVariable" && item.start.line == 2 && item.start.column == col("myV")
                && item.end.column == item.start.column + 6;
        }), "completion replaces the prefix after didChange");
        client.did_close(path);
        client.stop();
    }
    fs::remove_all(dir);
}
} // namespace

int main() {
    edit_tests();
    const char* clangd = std::getenv("GLITCH_CLANGD");
    if (clangd && *clangd) live_tests(clangd);
    else if (fs::exists("/usr/bin/clangd")) live_tests("/usr/bin/clangd");
    else std::puts("SKIP live checks: set GLITCH_CLANGD to run with a local clangd");
    return failures ? 1 : 0;
}
