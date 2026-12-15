#pragma once

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>

#include <cstdint>
#include <set>

#include "code_buffer.hpp"
#include "gui/ui.hpp"

namespace code {

struct BreakMark {
    int line = 0; // 1-based
    bool enabled = true;
};

// An entry of the completion popup fed by the language server.
struct CompletionItem {
    std::string label;
    std::string detail;
    std::string insert;
    Pos start{-1,-1};
    Pos end{-1,-1};
};

// Monospace text view with line numbers, syntax colours, caret and selection.
class Editor {
public:
    Buffer buf;

    void set_font(TTF_Font* mono);
    void set_viewport(ui::Rect r) { view_ = r; }
    void fold(bool collapse);

    void draw(ui::Context& ctx);

    // Pointer, in window coordinates.
    void press(float x, float y, bool extend);
    void drag(float x, float y);
    void release() { dragging_ = false; scrollbar_dragging_ = false; }
    void wheel(float lines);
    bool scrollbar_hit(float x, float y) const;
    void scrollbar_press(float y);
    void scrollbar_drag(float y);
    bool scrollbar_dragging() const { return scrollbar_dragging_; }

    // Keyboard and text input. Returns false when the key is not an editor command.
    bool key(SDL_Keycode key, SDL_Keymod mod);
    void text(const char* utf8);

    int page_lines() const;
    void reveal() { ensure_caret_visible(); }
    void set_diag_lines(std::vector<int> errors, std::vector<int> warnings) { diag_errors_ = std::move(errors); diag_warnings_ = std::move(warnings); }
    // The line where the program is stopped (1-based, 0: none) and the breakpoints in the gutter.
    void set_debug_marks(int stop_line, std::vector<BreakMark> marks) { debug_line_ = stop_line; debug_marks_ = std::move(marks); }

    // LSP popups: completion list and hover text, drawn over the text.
    void show_completions(std::vector<CompletionItem> items);
    void hide_completions();
    bool completions_open() const { return completion_open_; }
    void set_hover(std::string text) { hover_text_ = std::move(text); }
    void clear_hover() { hover_text_.clear(); }
    // Caret position under a pointer, in window coordinates.
    Pos pos_at(float x, float y) const;

private:
    TTF_Font* font_ = nullptr;
    ui::Rect view_;
    float advance_ = 8.0f;
    float line_h_ = 16.0f;
    float gutter_w_ = 40.0f;
    float scroll_px_ = 0.0f;
    bool dragging_ = false;
    bool scrollbar_dragging_ = false;
    float scrollbar_drag_offset_ = 0.0f;
    ui::Rect scrollbar_track_{};
    ui::Rect scrollbar_thumb_{};
    std::uint64_t blink_tick_ = 0;
    std::uint32_t last_click_ms_ = 0;
    int click_count_ = 0;
    float last_click_x_ = 0.0f;
    float last_click_y_ = 0.0f;
    std::vector<int> diag_errors_;
    std::vector<int> diag_warnings_;
    int debug_line_ = 0;
    std::vector<BreakMark> debug_marks_;
    std::vector<CompletionItem> completions_;
    int completion_index_ = 0;
    int completion_first_ = 0;
    bool completion_open_ = false;
    std::string hover_text_;

    // A folded block has a single visible row, while the buffer, diagnostics,
    // breakpoints and LSP always address the original document lines.
    mutable Blocks blocks_;
    mutable std::uint64_t parsed_ = 0;
    mutable std::set<int> folded_;
    mutable std::vector<int> rows_;
    void sync_blocks() const;
    void rebuild_rows() const;
    int row_of(int line) const;
    int line_at(int row) const;
    int row_count() const;
    void set_fold(int line, bool collapse);
    float text_x() const;
    int column_of(const std::string& line, float x) const;
    void accept_completion();
    void draw_lsp_popups(ui::Context& ctx);
    void ensure_caret_visible();
    void touch_caret();
    void select_word_at(Pos p);
    void select_line_at(int line);
};

} // namespace code
