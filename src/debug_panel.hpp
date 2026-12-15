#pragma once

#include <SDL3/SDL.h>

#include <string>
#include <vector>

#include "debug_view.hpp"
#include "gui/line_edit.hpp"
#include "gui/ui.hpp"

namespace debug {

// The debugger column of the main window: the control buttons, the stack, the local
// variables, the breakpoints and the debugger console. It draws itself and reports what
// the user asked for; the application runs the requests.
class Panel {
public:
    enum class Tab { Stack, Locals, Breakpoints, Console };

    struct Request {
        enum class Kind { Run, SelectFrame, OpenSpot, ToggleSpot, DeleteSpot, Command };
        Kind kind = Kind::Run;
        Action action = Action::None; // Run
        int index = 0;                // SelectFrame: frame level; the rest: index into the breakpoint list
        std::string text;             // Command
    };

    void draw(ui::Context& ctx, const ui::Fonts& fonts, ui::Rect r, const Snapshot& snap,
              const std::vector<Spot>& spots);

    // Console input. Only used while the console field has the focus.
    bool console_focused() const { return console_focus_; }
    void blur() { console_focus_ = false; }
    bool key(SDL_Keycode key, SDL_Keymod mod);
    void text(const char* utf8);
    void wheel(float lines);

    void select_tab(Tab tab) { tab_ = tab; }
    void set_selected_frame(int level) { frame_level_ = level; }
    std::vector<Request> take_requests();

private:
    Tab tab_ = Tab::Stack;
    float scroll_[4] = {0, 0, 0, 0};
    int frame_level_ = 0;
    ui::LineEdit input_;
    bool console_focus_ = false;
    std::vector<Request> requests_;

    void draw_stack(ui::Context& ctx, const ui::Fonts& fonts, ui::Rect list, const Snapshot& snap);
    void draw_locals(ui::Context& ctx, const ui::Fonts& fonts, ui::Rect list, const Snapshot& snap);
    void draw_breakpoints(ui::Context& ctx, const ui::Fonts& fonts, ui::Rect list, const Snapshot& snap,
                          const std::vector<Spot>& spots);
    void draw_console(ui::Context& ctx, const ui::Fonts& fonts, ui::Rect list, const Snapshot& snap);
    void draw_input(ui::Context& ctx, const ui::Fonts& fonts, ui::Rect r);
    void message(ui::Context& ctx, const ui::Fonts& fonts, ui::Rect list, const std::string& text);
    int clamp_scroll(int tab, int count, int visible);
};

} // namespace debug
