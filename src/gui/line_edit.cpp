#include "gui/line_edit.hpp"

namespace ui {

void LineEdit::set(const std::string& text, bool select_all) {
    buf_.load(text);
    if (select_all) {
        buf_.select_all();
    } else {
        buf_.set_caret(code::Pos{0, static_cast<int>(text.size())}, false);
    }
}

bool LineEdit::key(SDL_Keycode key, SDL_Keymod mod) {
    const bool shift = (mod & SDL_KMOD_SHIFT) != 0;
    const bool ctrl = (mod & SDL_KMOD_CTRL) != 0;
    switch (key) {
        case SDLK_BACKSPACE:
            buf_.backspace();
            return true;
        case SDLK_DELETE:
            buf_.delete_forward();
            return true;
        case SDLK_LEFT:
            buf_.move(code::Buffer::Move::Left, shift, 1);
            return true;
        case SDLK_RIGHT:
            buf_.move(code::Buffer::Move::Right, shift, 1);
            return true;
        case SDLK_HOME:
            buf_.move(code::Buffer::Move::LineStart, shift, 1);
            return true;
        case SDLK_END:
            buf_.move(code::Buffer::Move::LineEnd, shift, 1);
            return true;
        case SDLK_A:
            if (!ctrl) return false;
            buf_.select_all();
            return true;
        case SDLK_C:
            if (!ctrl) return false;
            SDL_SetClipboardText(buf_.selected_text().c_str());
            return true;
        case SDLK_X:
            if (!ctrl) return false;
            if (buf_.has_selection() && SDL_SetClipboardText(buf_.selected_text().c_str()))
                buf_.backspace();
            return true;
        case SDLK_V: {
            if (!ctrl) return false;
            char* clip = SDL_GetClipboardText();
            if (clip) {
                insert(clip);
                SDL_free(clip);
            }
            return true;
        }
        default:
            return false;
    }
}

void LineEdit::insert(const char* utf8) {
    std::string clean;
    for (const char* p = utf8; *p; ++p) {
        if (*p != '\n' && *p != '\r') clean += *p;
    }
    buf_.insert(clean);
}

} // namespace ui
