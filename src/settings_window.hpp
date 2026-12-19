#pragma once

#include <SDL3/SDL.h>

#include <functional>
#include <map>
#include <string>
#include <vector>

#include "code_buffer.hpp"
#include "gui/fontbook.hpp"
#include "gui/ui.hpp"

namespace ide {

// What the settings window shows about one target.
struct TargetInfo {
    std::string name;          // target name, as in targets/
    std::string prefix;        // toolchain prefix, for example arm-none-eabi-
    std::string sdk_path;      // SDK folder from the settings, may be empty
    bool sdk_required = true;  // target needs an external SDK
    bool sdk_ok = false;       // the folder exists and holds the linker script
    std::string toolchain_dir; // folder with the compiler from the settings, may be empty
    bool toolchain_ok = false; // the compiler is found
    std::string toolchain_version;
    bool can_download = false; // the target has a toolchain archive for this system
};

// A separate window with the IDE settings. Edits go to a draft that is applied by "Применить".
class SettingsWindow {
public:
    using Values = std::map<std::string, std::string>;
    using Action = std::function<void(const std::string& action, const std::string& arg)>;

    bool open(const ui::Palette& palette, const ui::Fonts& fonts);
    void close();
    bool is_open() const { return window_ != nullptr; }
    SDL_Window* window() const { return window_; }
    bool close_requested() const { return close_requested_; }
    void clear_close_request() { close_requested_ = false; }
    void set_palette(const ui::Palette& palette) { ctx_.palette = palette; }

    void set_action(Action action) { action_ = std::move(action); }
    void set_targets(std::vector<TargetInfo> targets) { targets_ = std::move(targets); }
    void set_info(const std::string& info) { info_ = info; }
    void set_values(const Values& values);
    void set_value(const std::string& key, const std::string& value);
    Values draft();                     // the values, including the field being edited
    std::string value(const std::string& key) const;

    void handle_event(const SDL_Event& e);
    void frame();
    bool save_screenshot(const std::string& path);

    int section() const { return section_; }
    void select_section(int section);
    bool widget(const std::string& id, ui::Rect& out) const;

private:
    struct Hit {
        ui::Rect rect;
        std::string id;
    };

    void emit(const std::string& action, const std::string& arg);
    void handle_hit(const std::string& id);
    void register_hit(const std::string& id, const ui::Rect& r);
    void draw_nav();
    void draw_footer();
    void draw_section();
    void draw_compiler();
    void draw_build();
    void draw_flash();
    void draw_sdk();
    void draw_interface();
    void draw_field(const ui::Rect& r, const std::string& key, const std::string& placeholder);
    void text_line(float x, float& y, const std::string& text, SDL_Color color, bool bold = false);
    void field_row(float x, float& y, const std::string& key, const std::string& label, float field_w,
                   const std::string& placeholder);
    void check_row(float x, float& y, const std::string& key, const std::string& label);
    void dropdown_row(float x, float& y, const std::string& key, const std::string& label,
                      const std::vector<std::string>& items, const std::vector<std::string>& values);
    void button_at(const ui::Rect& r, const std::string& id, const std::string& label,
                   const std::string& action, const std::string& arg, bool enabled = true);

    void focus(const std::string& key);
    void commit_focus();
    void edit_key(SDL_Keycode key, SDL_Keymod mod);
    void insert_text(const char* text);
    void sync_focus_value();
    std::string value_of(const std::string& key) const;
    void set_clip(const ui::Rect& r);
    void clear_clip();

    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    int width_ = 860;
    int height_ = 600;
    bool close_requested_ = false;

    ui::Context ctx_;
    ui::Fonts fonts_;
    Action action_;
    std::vector<TargetInfo> targets_;
    std::string info_;

    int section_ = 0;
    float scroll_ = 0, content_h_ = 0, drag_y_ = -1;
    ui::Rect thumb_{};
    void scroll_to(float offset);
    Values values_;
    std::string focus_key_;
    code::Buffer focus_buf_;
    std::vector<Hit> hits_;
    std::map<std::string, ui::Rect> rects_;
};

} // namespace ide
