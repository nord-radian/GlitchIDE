#pragma once

#include <SDL3/SDL.h>

#include <string>

#include "code_buffer.hpp"

namespace ui {

// One line of editable text with caret, selection and clipboard.
class LineEdit {
public:
    void set(const std::string& text, bool select_all = false);
    std::string text() const { return buf_.text(); }
    const code::Buffer& buffer() const { return buf_; }

    // Editing keys. Returns false when the key does not edit the text.
    bool key(SDL_Keycode key, SDL_Keymod mod);
    // Typed text; line breaks are dropped.
    void insert(const char* utf8);

private:
    code::Buffer buf_;
};

} // namespace ui
