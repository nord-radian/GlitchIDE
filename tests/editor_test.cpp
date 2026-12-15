#include <cstdio>
#include <string>

#include "code_buffer.hpp"
#include "code_editor.hpp"
#include "highlight.hpp"

namespace {

int failures = 0;

void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}

void buffer_tests() {
    code::Buffer b;
    b.insert("abc");
    check(b.text() == "abc" && b.caret().col == 3, "insert keeps caret after text");

    b.load("    x");
    b.set_caret(code::Pos{0, 5}, false);
    b.newline();
    check(b.text() == "    x\n    " && b.caret().line == 1 && b.caret().col == 4,
          "newline keeps indentation");

    b.load("ab\ncd");
    b.set_caret(code::Pos{1, 0}, false);
    b.backspace();
    check(b.text() == "abcd" && b.caret().line == 0 && b.caret().col == 2,
          "backspace at line start joins lines");

    b.load("");
    b.insert("привет");
    check(b.caret().col == 12, "caret counts bytes of cyrillic text");
    b.backspace();
    check(b.text() == "приве", "backspace removes a whole UTF-8 character");

    b.load("");
    b.insert("a");
    b.insert("b");
    b.insert("c");
    check(b.text() == "abc", "typing");
    b.undo();
    check(b.text().empty(), "typing burst is one undo step");
    b.redo();
    check(b.text() == "abc", "redo after undo");

    b.load("one\ntwo\nthree");
    b.select_all();
    b.insert("z");
    check(b.text() == "z", "selection is replaced by typed text");
    b.undo();
    check(b.text() == "one\ntwo\nthree", "undo restores replaced selection");

    b.load("a\nb\nc");
    b.set_caret(code::Pos{0, 0}, false);
    b.set_caret(code::Pos{2, 1}, true);
    b.indent(false);
    check(b.text() == "    a\n    b\n    c", "indent of a multi-line selection");
    b.indent(true);
    check(b.text() == "a\nb\nc", "outdent of a multi-line selection");

    b.load("x");
    b.set_caret(code::Pos{0, 1}, false);
    b.delete_forward();
    check(b.text() == "x", "delete at end of document does nothing");
    b.set_caret(code::Pos{0, 0}, false);
    b.delete_forward();
    check(b.text().empty(), "delete forward removes a character");
}

void history_tests() {
    code::Buffer b;
    b.insert("abc");
    b.mark_saved();
    const auto revision = b.revision();
    b.insert("d");
    check(b.undo() && b.text() == "abc" && !b.modified() && b.revision() > revision,
          "undo stops at the last save and revision stays monotonic");
    check(b.redo() && b.text() == "abcd" && b.modified(), "redo after save marks dirty");
    b.mark_saved();
    b.undo();
    b.insert("e");
    check(b.modified() && !b.redo(), "a branch at the same undo depth is not the saved state");
    b.load("foo foo");
    b.insert("// ");
    b.set_caret({0, 3}, false);
    b.set_caret({0, 6}, true);
    b.replace_all("// bar bar");
    check(b.undo() && b.text() == "// foo foo" && b.selected_text() == "foo", "replace all undoes in one step");
    check(b.undo() && b.text() == "foo foo" && !b.modified(), "replace all preserves previous undo history");

    const std::string bom = "\xEF\xBB\xBF";
    const std::string input = bom + "a\r\nб\r\nc\nend\r";
    b.load(input);
    check(b.file_text() == input && b.text() == "a\nб\nc\nend\n", "UTF-8 BOM and mixed line endings round-trip");
    b.set_caret({1,1}, false);
    check(b.caret() == code::Pos{1,0}, "a caret never splits a UTF-8 character");
    b.replace({1,0}, {2,1}, "🙂\r\nтекст");
    check(b.text() == "a\n🙂\nтекст\nend\n" && b.file_text() == bom + "a\r\n🙂\r\nтекст\nend\r",
          "multiline replacement uses the document EOL and retains neighbouring endings");
    const auto replaced = b.file_text();
    check(b.undo() && b.file_text() == input && b.redo() && b.file_text() == replaced,
          "range undo and redo retain the on-disk representation");
    b.replace({1,0}, {2,10}, "");
    check(b.text() == "a\n\nend\n" && b.undo() && b.file_text() == replaced, "empty replacement removes range");
    b.load("a\r\nb");
    b.set_caret({1,1}, false);
    b.newline();
    check(b.file_text() == "a\r\nb\r\n", "new lines inherit the document EOL");
    b.delete_line();
    check(b.undo() && b.text() == "a\nb\n" && b.redo() && b.text() == "a\nb", "undo and redo deletion at EOF");
    b.move_lines(-1);
    check(b.text() == "b\na" && b.undo() && b.text() == "a\nb", "moving lines captures both affected neighbours");
    b.set_caret({1,1}, false);
    b.delete_word_back();
    b.delete_word_back();
    check(b.undo() && b.text() == "a\n", "undo word deletion across a line break");

    // A snapshot per edit here used to keep hundreds of copies of the entire text.
    std::string many;
    for (int i = 0; i < 10000; ++i) many += "void foo();\n";
    b.load(many);
    for (int i = 0; i < 305; ++i) b.replace({i, 0}, {i, 4}, "int");
    int steps = 0;
    while (b.undo()) ++steps;
    check(steps == 300 && b.line(4) == "int foo();" && b.line(5) == "void foo();", "bounded history on a large file");
}

void editor_tests() {
    code::Editor ed;
    ed.set_viewport({0, 0, 640, 320});
    ed.buf.load("uniqueFun");
    ed.buf.set_caret({0,9}, false);
    ed.show_completions({{"uniqueFunctionName", "", "uniqueFunctionName", {0,0}, {0,9}}});
    ed.key(SDLK_TAB, SDL_KMOD_NONE);
    check(ed.buf.text() == "uniqueFunctionName" && ed.buf.undo() && ed.buf.text() == "uniqueFun",
          "completion replaces the entire text edit range and undoes once");
    ed.show_completions({{"uniqueFunctionName", "", "uniqueFunctionName"}});
    ed.key(SDLK_RETURN, SDL_KMOD_NONE);
    check(ed.buf.text() == "uniqueFunctionName", "completion without textEdit replaces the typed prefix");
    ed.key(SDLK_X, SDL_KMOD_CTRL);
    check(ed.buf.text() == "uniqueFunctionName", "cut without selection never deletes a character");
    ed.buf.load("");
    ed.text("{");
    ed.text("}");
    check(ed.buf.text() == "{}" && ed.buf.caret().col == 2, "typing the auto-inserted closing brace skips it");

    code::Blocks blocks;
    ed.buf.load("void f() {\n  /* }\n     */ if (s[0] == '}') {\n    puts(\"}\"); // }\n  }\n}\nint x;");
    blocks.scan(ed.buf);
    check(blocks.end(0) == 5 && blocks.end(2) == 4 && blocks.in_comment(2),
          "folds ignore braces in strings, comments and character literals");
    check(blocks.partner({0,9}) == code::Pos{5,0} && blocks.partner({5,0}) == code::Pos{0,9}
          && blocks.partner({1,5}).line == -1, "bracket partners work both ways, ignoring comments");
    const auto chord = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT);
    ed.key(SDLK_LEFTBRACKET, chord);
    check(ed.pos_at(90, 17).line == 6 && !ed.buf.modified(), "folding leaves source and line numbers intact");
    ed.key(SDLK_DOWN, SDL_KMOD_NONE);
    check(ed.buf.caret().line == 6, "arrow navigation skips hidden rows");
    ed.key(SDLK_UP, SDL_KMOD_NONE);
    ed.key(SDLK_RIGHTBRACKET, chord);
    check(ed.pos_at(90,17).line == 1, "unfolding restores pointer mapping");
    ed.fold(true);
    ed.buf.set_caret({3,5}, false);
    ed.reveal();
    check(ed.pos_at(90,49).line == 3, "navigation into folded code reveals the destination");
    ed.buf.load("auto s = R\"tag({\n})tag\";\n{}");
    blocks.scan(ed.buf);
    check(blocks.end(0) < 0 && blocks.partner({2,0}) == code::Pos{2,1}, "raw strings are skipped by the bracket matcher");
}

void highlight_tests() {
    const auto states = code::comment_states({"int a; /* open", "still inside */ int b;", "c"});
    check(!states[0] && states[1] && !states[2], "block comment spans lines");

    auto kind_of = [](const std::string& line, const std::string& word) {
        for (const auto& s : code::highlight_line(line, false)) {
            if (line.substr(static_cast<std::size_t>(s.begin), static_cast<std::size_t>(s.end - s.begin)) == word) {
                return s.kind;
            }
        }
        return code::Tok::Plain;
    };
    check(kind_of("class Widget final : public Base {", "class") == code::Tok::Keyword
              && kind_of("class Widget final : public Base {", "final") == code::Tok::Keyword
              && kind_of("class Widget final : public Base {", "public") == code::Tok::Keyword,
          "C++ keywords class/final/public are coloured");
    check(kind_of("namespace ui { template<typename T> struct S; }", "namespace") == code::Tok::Keyword
              && kind_of("namespace ui { template<typename T> struct S; }", "template") == code::Tok::Keyword
              && kind_of("namespace ui { template<typename T> struct S; }", "typename") == code::Tok::Keyword,
          "C++ keywords namespace/template/typename are coloured");
    check(kind_of("auto p = static_cast<nullptr_t>(x);", "static_cast") == code::Tok::Keyword
              && kind_of("auto p = static_cast<nullptr_t>(x);", "nullptr_t") == code::Tok::Type,
          "C++ cast and nullptr_t are coloured");
    check(kind_of("uintptr_t a; intptr_t b;", "uintptr_t") == code::Tok::Type
              && kind_of("uintptr_t a; intptr_t b;", "intptr_t") == code::Tok::Type,
          "intptr_t/uintptr_t are coloured as types");
    check(kind_of("#ifdef BOARD_A", "ifdef") == code::Tok::Preproc
              && kind_of("#include <cstdint>", "include") == code::Tok::Preproc,
          "preprocessor directives are coloured");

    const auto spans = code::highlight_line("int x = 0x1F; // done", false);
    bool type = false, number = false, comment = false;
    for (const auto& s : spans) {
        if (s.kind == code::Tok::Type) type = true;
        if (s.kind == code::Tok::Number) number = true;
        if (s.kind == code::Tok::Comment) comment = true;
    }
    check(type && number && comment, "C line: type, number and comment are coloured");

    const auto kw = code::highlight_line("static void f(void)", false);
    bool keyword = false;
    for (const auto& s : kw) {
        if (s.kind == code::Tok::Keyword) keyword = true;
    }
    check(keyword, "C keyword is coloured");

    const auto pp = code::highlight_line("#define LED 500u", false);
    bool all_preproc = !pp.empty();
    for (const auto& s : pp) {
        if (s.kind != code::Tok::Preproc && s.kind != code::Tok::Number) all_preproc = false;
    }
    check(all_preproc, "preprocessor line");
}

} // namespace

int main() {
    buffer_tests();
    history_tests();
    editor_tests();
    highlight_tests();
    std::printf("%s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
