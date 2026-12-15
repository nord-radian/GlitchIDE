#pragma once

#include <cstdint>
#include <deque>
#include <string>
#include <utility>
#include <vector>

namespace code {

// A position in the text: line index and byte offset inside the line.
struct Pos {
    int line = 0;
    int col = 0;
    bool operator==(const Pos& o) const { return line == o.line && col == o.col; }
    bool operator<(const Pos& o) const { return line < o.line || (line == o.line && col < o.col); }
};

// Plain text model for the code editor: lines of UTF-8 text, caret, selection,
// clipboard-free editing operations and snapshot undo/redo.
class Buffer {
public:
    Buffer();

    void load(const std::string& text);
    std::string text() const;      // LF and no BOM for the editor and LSP
    std::string file_text() const; // exact on-disk encoding of the line endings and UTF-8 BOM
    std::uint64_t revision() const { return revision_; }
    int changed_line() const { return changed_line_; } // -1 for changes spanning multiple lines
    void replace(Pos from, Pos to, const std::string& utf8);
    void replace_all(const std::string& utf8);

    const std::vector<std::string>& lines() const { return lines_; }
    int line_count() const { return static_cast<int>(lines_.size()); }
    const std::string& line(int i) const { return lines_[i]; }

    Pos caret() const { return caret_; }
    Pos anchor() const { return anchor_; }
    bool has_selection() const { return !(caret_ == anchor_); }
    std::pair<Pos, Pos> selection() const;
    std::string selected_text() const;

    enum class Move { Left, Right, Up, Down, LineStart, LineEnd, DocStart, DocEnd, PageUp, PageDown, WordLeft, WordRight };
    void move(Move m, bool extend, int page_lines);
    void set_caret(Pos p, bool extend);
    void select_all();

    void insert(const std::string& utf8);
    void newline();
    void backspace();
    void delete_forward();
    void delete_word_back();
    void delete_word_forward();
    void indent(bool outdent);
    void duplicate_line_or_selection();
    void delete_line();
    void move_lines(int delta); // -1 up, +1 down
    void toggle_line_comment();

    bool undo();
    bool redo();

    bool modified() const { return state_ != saved_; }
    void mark_saved() { saved_ = state_; last_kind_ = Kind::Other; }
    void mark_modified() { saved_ = 0; last_kind_ = Kind::Other; }

private:
    enum class Kind { Other, Typing };
    enum class Eol : unsigned char { LF, CRLF, CR };
    // Only the affected lines are stored. The unchanged suffix is never copied,
    // even for a long sequence of edits at the top of a large file.
    struct Change {
        int first, suffix;
        std::vector<std::string> lines;
        std::vector<Eol> endings;
        Pos caret, anchor;
        std::uint64_t state;
        std::size_t bytes;
    };
    struct History {
        std::deque<Change> entries;
        std::size_t bytes = 0;
        void push(Change change);
    };
    Change capture(int first, int last) const;
    bool restore(History& from, History& to);
    void begin_edit(Kind kind);
    void begin_edit(Kind kind, int first, int last);
    Pos insert_at(Pos at, const std::string& s);
    void erase_range(Pos a, Pos b);
    void erase_selection();
    Pos clamp(Pos p) const;

    std::vector<std::string> lines_;
    Pos caret_;
    Pos anchor_;
    std::vector<Eol> endings_{Eol::LF};
    Eol preferred_ = Eol::LF;
    bool bom_ = false;
    History undo_, redo_;
    Kind last_kind_ = Kind::Other;
    // A revision is monotonic. The state ID travels with undo/redo so only a
    // return to the actual save point clears the dirty flag.
    std::uint64_t revision_ = 1, state_ = 1, saved_ = 1;
    int changed_line_ = -1;
};

// A single pass supplies C/C++ bracket pairs, folding bounds and comment
// state for syntax colouring. All positions are in the buffer's byte units.
class Blocks {
public:
    void scan(const Buffer& buf);
    bool update_line(const Buffer& buf, int line);
    Pos partner(Pos at) const;  // {-1,-1} if unmatched or not code
    int end(int line) const { return ends_[line]; } // -1 if not a multiline block
    bool in_comment(int line) const { return states_[line] == State::Comment; }
    int line_count() const { return static_cast<int>(ends_.size()); }

private:
    enum class State : unsigned char { Code, Comment, ContinuedString };
    struct Bracket {
        Pos pos;
        char symbol;
        int partner = -1;
    };
    std::vector<Bracket> brackets_;
    std::vector<int> ends_;
    std::vector<State> states_;
};

} // namespace code
