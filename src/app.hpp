#pragma once

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <future>
#include "gui/line_edit.hpp"
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "analysis.hpp"
#include "analysis_window.hpp"
#include "chip_window.hpp"
#include "tools.hpp"
#include "builder.hpp"
#include "catalog.hpp"
#include "code_editor.hpp"
#include "editor_files.hpp"
#include "debug_panel.hpp"
#include "debug_session.hpp"
#include "debug_view.hpp"
#include "diagnostics.hpp"
#include "flash.hpp"
#include "flash_window.hpp"
#include "gui/fontbook.hpp"
#include "gui/ui.hpp"
#include "job.hpp"
#include "lsp.hpp"
#include "monitor_window.hpp"
#include "library.hpp"
#include "library_window.hpp"
#include "pinout.hpp"
#include "pinout_window.hpp"
#include "probe.hpp"
#include "probe_window.hpp"
#include "problems_window.hpp"
#include "search.hpp"
#include "search_window.hpp"
#include "svd_window.hpp"
#include "readiness_window.hpp"
#include "start_window.hpp"
#include "project_tree.hpp"
#include "settings.hpp"
#include "settings_window.hpp"
#include "target.hpp"

namespace ide {

struct Options {
    std::string repo;     // корень репозитория: targets/, fonts/
    std::string data_dir; // настройки, загруженные SDK и компиляторы; пусто — каталог данных ОС
    std::string sdk;      // SDK для выбранной цели, из командной строки
    std::string open;     // проект или файл, открываемые при запуске
};

// Questions the IDE asks the user. The self-test replaces them with fixed answers.
struct Dialogs {
    std::function<bool(const std::string& question)> ask_yes_no;
    std::function<int(const std::string& document)> ask_save_changes; // 1 save, 2 discard, 0 cancel
    std::function<std::string(const std::string& title)> select_folder;
    std::function<std::string()> open_file;
    std::function<std::string(const std::string& name)> save_file_as;
};

class App {
public:
    struct Layout {
        ui::Rect title;
        ui::Rect create, open, save, chip, run, stop, monitor;
        ui::Rect menu_file, menu_edit, menu_view, menu_build, menu_debug, menu_tools; // grouped menus (VS Code / Keil style)
        ui::Rect target, build, config, flash, analysis, settings, theme, caption[3];
        ui::Rect tree, tabs, editor, console, status, debug;
        ui::Rect split_tree, split_console; // drag handles between the panels
        ui::Rect panel_output_tab, panel_problems_tab, panel_monitor_tab; // bottom panel tabs
        ui::Rect sidebar_project_tab, sidebar_search_tab;
    };

    explicit App(Options options);

    bool init();
    void shutdown();
    void handle_event(const SDL_Event& e);
    void dispatch(const SDL_Event& e);
    void frame();
    bool quit_requested() const { return quit_; }
    bool save_screenshot(const std::string& path);

    // Actions: the menu, the toolbar, shortcuts and the settings window call these.
    bool open_project(const std::string& dir);
    bool create_project(const std::string& dir);
    bool open_file(const std::string& path, int line = 0);
    bool save_file();
    bool save_file_as(); // asks for a new path and writes the tab there
    void new_file();
    bool close_tab(int index);
    void activate_tab(int index);
    void cycle_tab(int step);
    void build(bool flash_after = false);
    void set_build_env(const std::string& env);
    void cycle_build_env();
    const std::string& build_env() const { return project_env_; }
    void flush();       // build and flash only on success
    void reset_target(bool resume); // reset the board, or only resume it, without flashing
    void cancel_op();   // stops the running build, flash or download; the process is killed
    bool flash_request(flash::Request& req); // target and settings for the programmer
    void scan_probes(); // refresh the list of connected programmers and ports
    void open_chip_window();
    void open_svd_window(); // peripherals of the current target's SVD
    std::string target_file(const std::string& name) const; // targets/<arch>/<name>.json
    std::string target_dir(const std::string& name) const;  // folder of the target assets
    void install_tools(); // OpenOCD, dfu-util, avrdude, esptool for this system, into the data folder
    std::vector<ChipCard> chip_cards() const;
    mutable std::vector<ChipCard> chip_cards_cache_;
    mutable bool chip_cards_ready_ = false;
    void open_probe_window();
    void open_flash_window(); // the flash panel and the fuses/option bytes tab
    void open_monitor_window(); // opens the serial monitor on the selected port
    void open_pinout_window();
    void refresh_probe_window();
    void open_readiness_window();
    void refresh_readiness_window();
    void open_library_window();
    void refresh_library_window();
    void open_start_window();
    void refresh_start_window();
    void select_probe(const probe::Programmer& programmer);
    void set_probe(const std::string& port);
    void fetch_sdk(const std::string& name);
    void choose_sdk(const std::string& name);
    void set_sdk(const std::string& name, const std::string& path);
    void toggle_theme();
    void select_target(int index);
    void open_analysis();
    void open_settings();

    bool busy() const { return op_ != Op::None; }
    bool has_project() const { return !project_dir_.empty(); }
    const std::string& project_dir() const { return project_dir_; }
    const std::string& project_target() const { return project_target_; }
    std::string file_path() const { return active_tab_ >= 0 ? tabs_[active_tab_].path : std::string(); }
    bool editor_active() const { return active_tab_ >= 0; }
    int tab_count() const { return static_cast<int>(tabs_.size()); }
    int active_tab() const { return active_tab_; }
    bool light_theme() const { return light_; }
    code::Editor& editor() { return current_editor(); }
    ProjectTree& tree() { return tree_; }
    const std::vector<std::string>& targets() const { return targets_; }
    std::string sdk_for(const std::string& name) const;
    bool build_ok() const { return last_build_ok_; }
    const std::vector<diag::Diagnostic>& diagnostics() const { return diags_; }
    const Layout& layout() const { return layout_; }
    const std::vector<std::pair<ui::Rect, diag::Diagnostic>>& console_rows() const { return console_hits_; }
    std::vector<std::string> console_text() const;
    AnalysisWindow& analysis() { return analysis_; }
    SettingsWindow& settings_window() { return settings_window_; }
    SDL_Window* main_window() const { return window_; }
    ChipWindow& chip_window() { return chip_window_; }
    SvdWindow& svd_window() { return svd_window_; }
    ProbeWindow& probe_window() { return probe_window_; }
    ReadinessWindow& readiness_window() { return readiness_window_; }
    StartWindow& start_window() { return start_window_; }
    LibraryWindow& library_window() { return library_window_; }
    PinoutWindow& pinout_window() { return pinout_window_; }
    FlashWindow& flash_window() { return flash_window_; }
    MonitorWindow& monitor_window() { return monitor_window_; }
    Dialogs& dialogs() { return hooks_; }
    const analysis::Report& report() const { return report_; }
    bool has_report() const { return has_report_; }
    std::vector<TargetInfo> target_infos() const;
    bool has_disasm() const { return has_disasm_; }
    const analysis::Disassembly& disassembly() const { return disasm_; }
    int target_index() const { return target_index_; }
    const std::vector<probe::Programmer>& programmers() const { return programmers_; }
    const std::string& selected_port() const { return selected_port_; }
    const debug::Session& debug_session() const { return debug_; }
    debug::Panel& debug_panel() { return debug_panel_; }
    const std::vector<debug::Spot>& debug_spots() const { return spots_; }
    bool debug_open() const { return debug_open_; }
    void set_debug_fixture(const debug::Snapshot& snap); // self-test: draws the panel from fixture data

private:
    enum class Op { None, Fetch, CopySdk, Build, Flash, Reset, Disasm, Toolchain, Tools, Fuse, Library };
    enum class Kind { Info, Ok, Warn, Err, Output };
    struct Line {
        std::string text;
        Kind kind = Kind::Output;
        bool has_diag = false;
        diag::Diagnostic diag;
    };

    static SDL_HitTestResult hit_test(SDL_Window* win, const SDL_Point* point, void* data);

    void compute_layout();
    void draw_titlebar();
    void draw_sidebar();
    void draw_search_sidebar();
    void draw_tree();
    void draw_editor();
    void draw_console();
    void draw_problems_panel();
    void draw_monitor_panel();
    void draw_panel_tabs();
    void draw_status();
    void draw_splitters();
    bool splitter_press(float x, float y); // true when a splitter was grabbed
    void draw_caption_icons(const ui::Rect& r, int which, bool maximized);
    void run_menu_action(int action);
    void new_project_dialog();
    void open_project_dialog();
    void open_file_dialog();
    void set_clip(const ui::Rect& r);
    void clear_clip();

    void poll_task();
    void on_output(const std::string& line);
    void finish_op();
    bool start_op(Op op, job::Work work, int timeout_s = 0);
    int flash_timeout() const; // flash.timeout_s: seconds before a flash or reset is killed, 0: no limit
    void add_line(const std::string& text, Kind kind, bool has_diag = false, const diag::Diagnostic& d = {});
    void rewrap_console(float max_w);
    void save_console_log();
    void copy_console_log();
    void export_compile_commands();
    void open_project_folder();
    struct Tab {
        editor_files::Contents baseline; // raw bytes from the last successful open/save
        std::unique_ptr<editor_files::Draft> draft;
        std::optional<std::uint64_t> draft_revision;
        std::string recovered_from;
        editor_files::Contents ignored_external;
        bool missing_notified = false;
        std::string path; // absolute; empty for a file that is not saved yet
        std::unique_ptr<code::Editor> editor;
        std::string vendor; // SDK-relative path while the tab shows the SDK file itself; empty once a project copy exists
    };
    struct TabHit {
        ui::Rect tab;
        ui::Rect close;
        int index = 0;
    };

    code::Editor& current_editor();
    std::unique_ptr<code::Editor> make_editor() const;
    int tab_index(const std::string& path) const;
    std::string tab_name(int index) const;
    std::string tab_label(int index) const;
    float tab_width(int index) const;
    void ensure_tab_visible(int index);
    void draw_tabs();
    bool tab_click(float x, float y, int button);
    enum class SaveMode { Normal, As, Copy, BeforeBuild };
    bool save_tab(int index, SaveMode mode = SaveMode::Normal);
    void checkpoint_tabs();
    void recover_tabs();
    void drop_recovery(Tab& tab);
    Uint64 next_checkpoint_ = 0;
    bool recovery_warned_ = false;
    bool confirm_all_tabs();
    void close_tabs_under(const std::string& path);
    void retarget_tabs(const std::string& from, const std::string& to);
    bool save_project_tabs();
    std::vector<std::string> recent_projects() const;
    void remember_project(const std::string& dir);
    void forget_recent_project(const std::string& dir);
    std::string active_rel() const;
    void refresh_tree();
    void process_tree_requests();
    void tree_request(const TreeRequest& r);
    // SDK files: opened read-only from the SDK (or from the project copy); the first edit or save copies them.
    bool open_sdk_file(const std::string& rel, int line = 0);
    bool copy_sdk_tab(int index);
    void copy_edited_sdk_tab();
    void move_item(const std::string& from, const std::string& to);
    void update_title();
    bool in_project(const std::string& path) const;
    std::string rel_path(const std::string& path) const;
    bool load_project_target(target::Target& t);
    void refresh_report();
    void start_disasm();
    void download_toolchain(const std::string& name);
    void find_toolchain(const std::string& name);
    void choose_toolchain(const std::string& name);
    bool sdk_ready(const target::Target& t, std::string& reason, bool cache = false) const;
    std::string toolchain_dir(const std::string& prefix) const;
    builder::Options build_options(const target::Target& t) const;
    SettingsWindow::Values settings_values() const;
    void apply_settings(const SettingsWindow::Values& values);
    void settings_action(const std::string& action, const std::string& arg);
    void refresh_settings_window();
    void save_settings();
    void restore_geometry();
    void save_geometry();

    // Flash panel: the window values go to settings, the actions build a
    // flash::Request and run it through start_op.
    void refresh_flash_window();
    void flash_window_action(FlashWindow::Action action);
    void apply_flash_window_settings();
    bool fill_flash_image(flash::Request& req);
    void run_flash_command(const std::string& command);

    void debug_command(debug::Key key, bool shift);
    void debug_action(debug::Action action);
    void debug_start();
    void debug_stop();
    void toggle_debug_panel();
    bool debug_key_event(const SDL_Event& e);
    void debug_toggle_breakpoint();
    void debug_remove_spot(std::size_t index);
    void debug_frame();
    void debug_sync();
    void debug_apply_marks();
    void debug_show_frame(const debug::Frame& f);
    std::string debug_source(const std::string& file) const;
    void draw_debug();

    // clangd is started on demand. A newer command supersedes any previous one.
    enum class LspCommand { Completion, Hover, Definition, References, Rename, Signature, Format, Fix };
    void lsp_start();
    void lsp_stop();
    void lsp_close(const std::string& path);
    void lsp_sync_file();
    void lsp_sync_tabs(bool force);
    void lsp_refresh_problems();
    void lsp_frame();
    void lsp_request(LspCommand command, code::Pos pos, const std::string& name = {});
    void lsp_completion();
    void lsp_hover();
    void lsp_definition(code::Pos pos);
    void lsp_references();
    void lsp_rename(const std::string& new_name);
    void lsp_signature();
    void lsp_format();
    void lsp_fix();
    void lsp_apply(const lsp::Changes& changes, const std::string& title, bool preview);
    void lsp_show_references(const std::vector<lsp::Location>& locations);
    void open_problems_window();
    void open_search_window();
    void run_project_search(const std::string& query, bool case_sensitive);
    void lsp_open_location(const lsp::Location& location);

    enum class FindMode { None, Find, Replace, GoTo, File, Symbol, Snippet, Rename, ProjectReplace };
    struct Jump { std::string path; code::Pos pos; };
    struct Choice { std::string label; std::string value; code::Pos pos; };
    std::vector<Jump> history_, bookmarks_;
    std::vector<Choice> choices_;
    std::vector<size_t> filtered_;
    int choice_index_ = 0;
    ui::Rect find_box_;
    std::vector<std::pair<ui::Rect, int>> choice_rows_;
    ui::LineEdit input_, replacement_;
    bool match_case_ = false, whole_word_ = false;
    bool picker() const;
    bool replacing() const;
    void remember_location();
    void jump_to(const Jump& jump);
    void go_back();
    void bookmark(bool toggle, bool previous);
    void reset_navigation();
    void filter_choices();
    void choose();
    void start_search(bool replace);
    void poll_search();
    void apply_preview();
    void sidebar_search();
    struct Query {
        std::string root, term, replacement;
        search::Options options;
        bool replace = false;
    };
    std::future<search::Result> search_job_;
    Query running_query_;
    bool discard_search_ = false;
    std::string sidebar_status_;
    std::optional<search::Result> preview_;
    void open_find_bar(FindMode mode);
    void close_find_bar();
    bool find_bar_active() const { return find_mode_ != FindMode::None; }
    void find_next(bool backward);
    void find_replace_one();
    void find_replace_all();
    void goto_line();
    void draw_find_bar();
    bool handle_find_event(const SDL_Event& e);

    Options opts_;
    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    int width_ = 1200;
    int height_ = 760;
    bool quit_ = false;
    bool light_ = false;
    int console_limit_ = 4000;

    md::FontBook fontbook_;
    ui::Fonts fonts_;
    ui::Context ui_;
    std::string tool_hint_;
    Uint64 hint_since_ = 0;
    code::Editor idle_editor_; // stands in for the editor while no file is open
    Settings settings_;
    Layout layout_;
    // Panel sizes, changed by dragging the splitters and remembered in the settings.
    float tree_w_ = 240.0f;
    float console_h_ = 190.0f;
    float console_h_saved_ = 190.0f; // restored when the bottom panel is shown again
    bool console_collapsed_ = false;
    bool tree_collapsed_ = false;
    float tree_w_saved_ = 240.0f;
    enum class Splitter { None, Tree, Console };
    Splitter split_drag_ = Splitter::None;
    Splitter split_hover_ = Splitter::None;
    Splitter split_click_ = Splitter::None;
    std::uint32_t split_click_ms_ = 0;
    SDL_Cursor* cursor_h_ = nullptr; // horizontal resize, for the split between the panels
    SDL_Cursor* cursor_v_ = nullptr; // vertical resize, for the console
    int cursor_kind_ = 0;            // 0 default, 1 cursor_h_, 2 cursor_v_
    AnalysisWindow analysis_;
    SettingsWindow settings_window_;
    ProbeWindow probe_window_;
    ReadinessWindow readiness_window_;
    LibraryWindow library_window_;
    StartWindow start_window_;
    FlashWindow flash_window_;
    MonitorWindow monitor_window_;
    PinoutWindow pinout_window_;
    ChipWindow chip_window_;
    SvdWindow svd_window_;
    ProblemsWindow problems_window_;
    SearchWindow search_window_;
    std::string pending_chip_; // chip picked in the chip window, creates a project after the frame
    std::uint32_t probe_scan_ms_ = 0; // when the programmer list was last rescanned
    Dialogs hooks_;

    debug::Session debug_;
    debug::Panel debug_panel_;
    bool debug_open_ = false;
    bool debug_hw_ = true;
    std::optional<debug::Snapshot> debug_fixture_;
    std::vector<debug::Spot> spots_; // breakpoints asked for in the IDE
    std::string debug_stop_path_;    // source of the frame shown as stopped, empty: none
    int debug_stop_line_ = 0;
    std::string debug_stop_key_;     // changes when the program stops somewhere else

    std::vector<std::string> targets_;
    std::vector<target::IndexEntry> index_; // targets/index.json, the list of chips
    int target_index_ = 0;
    std::string project_dir_;
    std::string project_name_;
    std::string project_target_;
    pinout::Pinout project_pinout_;
    std::string project_linker_;
    bool local_sdk_ = false, local_sdk_ready_ = false;
    bool uses_local_sdk(const target::Target& t) const;
    std::string build_sdk(const target::Target& t) const;
    bool prepare_sdk(const target::Target& t);
    std::string project_env_ = "debug";
    std::map<std::string, project::BuildEnv> project_envs_; // project's own linker script from project.ini, empty: the target's
    enum class SidebarMode { Project, Search };
    SidebarMode sidebar_mode_ = SidebarMode::Project;
    ui::LineEdit sidebar_query_;
    bool sidebar_case_ = false;
    bool sidebar_search_focus_ = false;
    std::vector<search::Match> sidebar_matches_;
    int sidebar_match_sel_ = -1;
    int sidebar_search_offset_ = 0;

    ProjectTree tree_;
    std::vector<Tab> tabs_;
    int active_tab_ = -1;
    float tabs_scroll_ = 0.0f;
    std::vector<TabHit> tab_hits_;

    std::vector<Line> console_;
    // Drawn rows: each line cut to the width of the panel. Rebuilt when a line is added or
    // the panel is resized, so a saved log keeps whole lines.
    std::vector<Line> console_rows_;
    float console_rows_w_ = 0.0f;
    bool console_rows_dirty_ = true;
    int console_offset_ = 0;      // first visible row, counted from the top of the log
    int console_total_rows_ = 0;  // set while drawing, used to clamp the wheel
    int console_visible_rows_ = 1;
    bool console_follow_ = true;  // stick to the last line while output arrives
    std::vector<std::pair<ui::Rect, diag::Diagnostic>> console_hits_;
    std::vector<diag::Diagnostic> diags_;
    enum class PanelTab { Output, Problems, Monitor };
    PanelTab panel_tab_ = PanelTab::Output;
    int problems_offset_ = 0;
    std::vector<std::pair<ui::Rect, diag::Diagnostic>> problem_hits_;
    int monitor_offset_ = 0;
    ui::LineEdit monitor_input_; // embedded serial monitor input (VS Code terminal style)
    bool last_build_ok_ = false;
    std::vector<std::string> build_log_;

    analysis::Report report_;
    bool has_report_ = false;
    analysis::Disassembly disasm_;
    bool has_disasm_ = false;
    std::vector<std::string> disasm_output_;

    job::Job task_;
    Op op_ = Op::None;
    bool pending_build_ = false;
    std::string pending_target_;
    std::string pending_prefix_;
    std::string pending_dir_;
    std::shared_ptr<std::string> fetch_root_;
    std::shared_ptr<std::string> toolchain_bin_;
    std::shared_ptr<builder::Result> build_result_;

    std::vector<probe::Programmer> programmers_;
    std::string selected_port_;
    bool pending_flash_ = false;
    bool build_invalidated_ = false;
    void invalidate_build();
    void flash_built_image();
    void check_external_files();
    void focus_search();
    std::map<std::string, std::int64_t> flash_sources_;
    std::map<std::string, std::int64_t> source_times() const;
    bool project_dirty() const;

    // clangd state.
    lsp::Client lsp_;
    bool lsp_started_ = false;
    struct LspDoc {
        std::string text;
        int version = 1;
        std::uint64_t revision = 0;
        std::uint64_t last_edit = 0;
        bool dirty = false;
    };
    struct LspRequest {
        LspCommand command;
        long long id;
        std::uint64_t started;
        std::string file;
        std::uint64_t revision;
        code::Pos caret;
        std::string name;
    };
    std::optional<LspRequest> lsp_pending_;
    std::map<std::string, LspDoc> lsp_docs_;
    std::map<std::string, std::vector<lsp::Diagnostic>> lsp_diags_;
    std::vector<lsp::Diagnostic> lsp_all_diags_;
    std::vector<std::string> lsp_queue_;
    bool lsp_project_scanned_ = false;

    // Output of the running fuse/option byte operation.
    std::shared_ptr<std::string> fuse_output_;
    std::string fuse_memory_;
    std::string fuse_write_value_;
    std::string option_read_file_;

    FindMode find_mode_ = FindMode::None;
    std::string last_find_;
    bool find_focus_replace_ = false;
    std::string find_status_;
};

} // namespace ide
