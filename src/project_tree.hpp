#pragma once

#include <SDL3/SDL.h>

#include <cstddef>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "gui/line_edit.hpp"
#include "gui/ui.hpp"
#include "project.hpp"

namespace ide {

// A change the user asked for in the tree. The App does it on disk and then refreshes the tree.
struct TreeRequest {
    enum class Kind { Create, Rename, Move, Remove, Open };
    Kind kind = Kind::Open;
    bool dir = false;   // Create: a folder, not a file
    std::string path;   // the item; for Create, the folder the new item goes into ("" is the project root)
    std::string name;   // Create and Rename: the new name
    std::string target; // Move: the folder the item goes into ("" is the project root)
};

// The project tree: folders that open and close, drag and drop, names typed in place and a
// context menu. It draws itself and reports what the user asked for; it never touches files.
class ProjectTree {
public:
    // One line as drawn. entry is -1 for the line where a new name is typed.
    struct Row {
        ui::Rect rect;
        int entry = -1;
    };
    struct MenuRow {
        ui::Rect rect;
        std::string label;
        std::string action;
    };

    void set_entries(std::vector<project::Entry> entries);
    const std::vector<project::Entry>& entries() const { return entries_; }
    // Selects an item and opens the folders above it.
    void select(const std::string& path);
    const std::string& selected() const { return selected_; }
    // Keeps open folders and the selection after an item was renamed or moved.
    void moved(const std::string& from, const std::string& to);
    void removed(const std::string& path);

    void set_focus(bool on) { focused_ = on; }
    bool has_focus() const { return focused_; }
    bool editing() const { return edit_.active; }
    // Escape: ends a name being typed, the menu and a drag.
    void cancel();

    // Each handler returns true when the tree used the event.
    bool mouse_down(float x, float y, int button);
    bool mouse_up(float x, float y, int button);
    bool mouse_move(float x, float y);
    bool wheel(float x, float y, float lines);
    bool key(SDL_Keycode key, SDL_Keymod mod);
    bool text(const char* utf8);

    void draw(ui::Context& ctx, const ui::Fonts& fonts, ui::Rect r, const std::string& title,
              const std::string& open_rel);
    void draw_overlay(ui::Context& ctx, const ui::Fonts& fonts);

    bool menu_open() const { return menu_.open; }
    const std::vector<MenuRow>& menu_rows() const { return menu_rows_; }
    const std::vector<Row>& rows() const { return rows_; }
    ui::Rect new_file_button() const { return file_button_; }
    ui::Rect new_folder_button() const { return dir_button_; }
    std::vector<TreeRequest> take_requests();

private:
    struct Line {
        int entry = -1;
        int depth = 0;
    };
    struct Edit {
        bool active = false;
        bool rename = false;   // false: a new item in `folder`; true: a new name for `original`
        bool dir = false;
        std::string folder;
        std::string original;
        ui::LineEdit field;
    };
    struct Menu {
        bool open = false;
        float x = 0.0f;
        float y = 0.0f;
        std::string target;    // the item the menu was opened on; empty for the project root
        bool target_dir = true;
        std::vector<std::pair<std::string, std::string>> items; // label, action; empty label is a separator
    };
    struct Drag {
        bool pressed = false;  // the left button went down on an item
        bool active = false;   // the pointer moved far enough: the item is being dragged
        float start_x = 0.0f;
        float start_y = 0.0f;
        float x = 0.0f;
        float y = 0.0f;
        std::string path;
        std::string target;    // folder under the pointer
        bool valid = false;
    };

    int find_entry(const std::string& rel) const;
    bool exists(const std::string& rel) const;
    // Read-only item of the SDK folder: no rename, delete, drag or new items inside it.
    bool vendor(const std::string& rel) const;
    int row_at(float x, float y) const;
    std::string creation_folder() const;
    void toggle(const std::string& rel);
    void expand_to(const std::string& rel);
    void begin_create(const std::string& folder, bool dir);
    void begin_rename(int entry);
    void end_edit();
    void commit_edit();
    void open_menu(float x, float y, int entry);
    void run_menu(const std::string& action);
    void click_row(int row);
    void update_drop(float x, float y);
    bool drop_allowed(const std::string& from, const std::string& folder) const;
    void request(TreeRequest::Kind kind, const std::string& path);
    void move_selection(int step);
    void scroll_to(float y);

    std::vector<project::Entry> entries_;
    std::set<std::string> open_;
    std::string selected_;
    bool focused_ = false;

    ui::Rect rect_;
    float scroll_ = 0.0f;
    float view_h_ = 0.0f;
    float content_h_ = 0.0f;
    bool scroll_drag_ = false;
    std::vector<Row> rows_;
    ui::Rect file_button_;
    ui::Rect dir_button_;

    Edit edit_;
    std::string error_;
    Menu menu_;
    std::vector<MenuRow> menu_rows_;
    Drag drag_;
    std::vector<TreeRequest> requests_;
};

} // namespace ide
